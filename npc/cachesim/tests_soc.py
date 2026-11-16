#!/usr/bin/env python3
"""Run the same flash image in NEMU and SoC, then compare PCs and cache counts."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--nemu", type=Path, default=ROOT / "nemu/build/riscv32-nemu-interpreter")
    p.add_argument("--dut", type=Path, default=ROOT / "simenv/build/SoC/sim_ysyxSoCFull")
    p.add_argument("--image", type=Path, help="optional deterministic SoC .bin; default is a 13-fetch loop")
    args = p.parse_args()
    out = HERE / "build/integration"
    out.mkdir(parents=True, exist_ok=True)
    image = args.image.resolve() if args.image else out / "loop.bin"
    if not args.image:
        # addi t0,zero,5; addi t0,t0,-1; bne t0,zero,-4; li a0,0; ebreak
        image.write_bytes(struct.pack("<5I", 0x00500293, 0xfff28293, 0xfe029ee3,
                                      0x00000513, 0x00100073))
    env = dict(os.environ, NVBOARD_HOME=str(ROOT / "nvboard"),
               SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", PERF_FILE=str(out / "dut.perf"))

    def execute(cmd, name, success):
        log = out / (name + ".log")
        with log.open("w") as f:
            result = subprocess.run([str(x) for x in cmd], stdout=f, stderr=subprocess.STDOUT,
                                    env=env, timeout=60)
        if result.returncode or success not in log.read_text():
            raise RuntimeError(f"{name} did not reach GOOD TRAP; see {log}")

    execute([args.nemu.resolve(), "-b", "--soc", f"--pc-trace={out / 'nemu.pc'}", image],
            "nemu", "HIT GOOD TRAP")
    execute([args.dut.resolve(), "--batch", image, "PERF_JSON=1",
             f"+icache_trace={out / 'dut.pc'}"], "dut", "HIT A GOOD TRAP")

    def pcs(path):
        return [int(s, 16) for row in path.read_text().splitlines()
                if (s := row.partition('#')[0].strip())]

    ref_pc, dut_pc = pcs(out / "nemu.pc"), pcs(out / "dut.pc")
    if ref_pc != dut_pc:
        raise RuntimeError(f"PC streams differ: NEMU={len(ref_pc)}, DUT={len(dut_pc)}; "
                           f"inspect {out}. Device polling/time-based programs may diverge.")
    print(f"PASS NEMU and RTL PC streams: {len(ref_pc)} identical fetches")
    ref = subprocess.check_output([str(HERE / "build/cachesim"), "--json", str(out / "nemu.pc")])
    (out / "ref.json").write_bytes(ref)
    if not args.image:
        expected = dict(inst_cnt=13, hit_cnt=8, miss_cnt=5, bypass_cnt=0)
        if json.loads(ref)["counters"]["IC"] != expected:
            raise RuntimeError("loop did not match hand-calculated counters")
    subprocess.run(["python3", str(HERE / "compare.py"), str(out / "ref.json"),
                    str(out / "dut.perf.json")], check=True)


if __name__ == "__main__":
    main()
