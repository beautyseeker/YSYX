#!/usr/bin/env python3
"""Hand-derived conflict/replacement cases and malformed-input regression tests."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
SIM = HERE / "build/cachesim"


def run(trace, *args, ok=True):
    p = subprocess.run([str(SIM), "--json", *args, "-"], input=trace,
                       text=True, capture_output=True)
    if ok and p.returncode:
        raise AssertionError(p.stderr)
    if not ok:
        return p.returncode
    return json.loads(p.stdout)


class CacheTests(unittest.TestCase):
    def counts(self, pcs, expected, *args):
        r = run("".join(f"{pc:08x}\n" for pc in pcs), *args)
        c = r["counters"]["IC"]
        self.assertEqual((c["hit_cnt"], c["miss_cnt"], c["bypass_cnt"]), expected)
        self.assertEqual(c["inst_cnt"], len(pcs))
        return r

    def test_direct_conflict_and_bypass(self):
        self.counts([0x30000000, 0x30000004, 0x30000000, 0x30000080,
                     0x30000000, 0x80000000, 0x80000000, 0x30000000], (2, 4, 2))

    def test_rr_does_not_promote_hits(self):
        # Fully associative A,B,A,C,A: RR evicts A, LRU evicts B.
        pcs = [0x30000000, 0x30000004, 0x30000000, 0x30000008, 0x30000000]
        self.counts(pcs, (1, 4, 0), "--lines", "2", "--ways", "2")
        self.counts(pcs, (2, 3, 0), "--lines", "2", "--ways", "2", "--policy", "lru")

    def test_sets_have_independent_pointers(self):
        self.counts([0x30000000, 0x30000008, 0x30000004, 0x3000000c,
                     0x30000010, 0x30000004, 0x30000008, 0x30000000],
                    (2, 6, 0), "--lines", "4", "--ways", "2")

    def test_three_ways_and_invalid_first(self):
        self.counts([0x20000000, 0x20000004, 0x20000008, 0x20000000,
                     0x2000000c, 0x20000004, 0x20000008, 0x20000000],
                    (3, 5, 0), "--lines", "3", "--ways", "3")

    def test_spatial_locality_tmt(self):
        r = self.counts([0x30000000, 0x30000004, 0x3000000c, 0x30000010],
                        (2, 2, 0), "--block-size", "16", "--miss-penalty", "12.5")
        self.assertEqual(r["estimated_tmt_cycles"], 25)
        self.assertEqual(r["miss_rate"], 0.5)

    def test_cacheability_boundaries(self):
        pcs = [0x1ffffffc, 0x20000000, 0x2ffffffc, 0x30000000, 0x3ffffffc, 0x40000000]
        self.counts(pcs, (0, 4, 2))
        self.counts([0x80000000] * 2, (1, 1, 0), "--cacheable", "all")

    def test_sdram_boundaries_and_bypass(self):
        # Last aligned word is cacheable; neighbors/SRAM/PSRAM/MMIO bypass.
        for pc in (0xa0000000, 0xa7fffffc):
            self.counts([pc, pc], (1, 1, 0))
        for pc in (0x9ffffffc, 0xa8000000, 0xaffffffc, 0x0f000000,
                   0x80000000, 0x10000000, 0x10002000, 0x02000000):
            self.counts([pc, pc], (0, 0, 2))

    def test_sdram_flash_conflict(self):
        # Same index, different tags: SDRAM must allocate and evict Flash.
        self.counts([0x30000000, 0xa0000000, 0xa0000000, 0x30000000], (1, 3, 0))
        self.counts([0x30000000, 0xa0000000, 0xa0000000, 0x30000000],
                    (2, 2, 0), "--ways", "2")

    def test_empty_comments_crlf(self):
        r = run("# header\n \t\r\n")
        self.assertEqual(r["miss_rate"], 0)
        self.assertIsNone(r["estimated_tmt_cycles"])
        self.assertEqual(run("  0X30000000 # hi\r\n30000000\n")["counters"]["IC"]["hit_cnt"], 1)

    def test_invalid(self):
        for trace in ("garbage", "100000000", "30000002", "-1", "0x", "30000000 junk"):
            with self.subTest(trace=trace):
                self.assertNotEqual(run(trace, ok=False), 0)
        for args in (("--ways", "0"), ("--lines", "3"), ("--block-size", "3"),
                     ("--ways", "64"), ("--policy", "random"), ("--miss-penalty", "nan"),
                     ("--miss-penalty", "-1"), ("--lines", "-2"), ("--cacheable", "x")):
            with self.subTest(args=args):
                self.assertNotEqual(run("", *args, ok=False), 0)

    def test_comparison_detects_performance_bug(self):
        with tempfile.TemporaryDirectory() as tmp:
            ref, dut = Path(tmp) / "ref.json", Path(tmp) / "dut.json"
            data = run("30000000\n30000000\n")
            ref.write_text(json.dumps(data))
            data["counters"]["IC"]["tmt_cyc"] = 20
            dut.write_text(json.dumps(data))
            def compare():
                return subprocess.run(["python3", str(HERE / "compare.py"), str(ref), str(dut)],
                                      capture_output=True).returncode
            self.assertEqual(compare(), 0)
            data["counters"]["IC"]["hit_cnt"] = 0
            data["counters"]["IC"]["miss_cnt"] = 2
            dut.write_text(json.dumps(data))
            self.assertEqual(compare(), 1)

    def test_three_dimensional_dse(self):
        with tempfile.TemporaryDirectory() as tmp:
            trace, out = Path(tmp) / "trace.pc", Path(tmp) / "out"
            trace.write_text("30000000\n30000004\n30000000\n")
            p = subprocess.run(["python3", str(HERE / "dse.py"), "--trace", str(trace),
                                "--cache-lines", "2,4", "--cache-sizes", "4,8",
                                "--ways", "1,2", "--penalty", "4:10",
                                "--output-dir", str(out)], text=True, capture_output=True)
            self.assertEqual(p.returncode, 0, p.stderr)
            data = json.loads((out / "dse.json").read_text())
            self.assertEqual(len(data["results"]), 8)
            self.assertEqual(data["metadata"]["accesses"], 3)
            self.assertIsNotNone(data["results"][0]["estimated_tmt_cycles"])
            self.assertIsNone(data["results"][-1]["estimated_tmt_cycles"])
            self.assertIn("| cache_lines | cache_size (B) | ways |", (out / "dse.md").read_text())


if __name__ == "__main__":
    unittest.main()
