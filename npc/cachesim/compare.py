#!/usr/bin/env python3
"""Compare cachesim --json with simenv PERF_JSON=1; fail on any count mismatch."""
import argparse
import json
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", help="cachesim --json output")
    parser.add_argument("dut", help="simenv <PERF_FILE>.json")
    args = parser.parse_args()
    try:
        with open(args.reference) as f:
            ref = json.load(f)["counters"]["IC"]
        with open(args.dut) as f:
            dut = json.load(f)["counters"]["IC"]
        failed = False
        for key in ("inst_cnt", "hit_cnt", "miss_cnt", "bypass_cnt"):
            a, b = ref[key], dut[key]
            if type(a) is not int or type(b) is not int or min(a, b) < 0:
                raise ValueError(f"invalid counter: {key}")
            ok = a == b
            failed |= not ok
            print(f"{'PASS' if ok else 'FAIL'} {key}: REF={a} DUT={b}")
        if failed:
            print("Check cache parameters, reset/stop boundaries and the PC stream. "
                  "Use +icache_trace=FILE for the exact DUT request stream.", file=sys.stderr)
            return 1
        if dut["miss_cnt"]:
            tmt = dut["tmt_cyc"]
            if type(tmt) is not int or tmt < 0:
                raise ValueError("invalid tmt_cyc")
            print(f"Measured miss penalty = {tmt / dut['miss_cnt']:.12g} cycles "
                  f"(TMT={tmt}, misses={dut['miss_cnt']}); reuse only for the same block size/timing setup; "
                  "recalibrate when the memory-region miss mix changes.")
        else:
            print("No cache misses: miss penalty cannot be calibrated.")
        return 0
    except (OSError, ValueError, KeyError, TypeError) as e:
        print(f"compare: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
