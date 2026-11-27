#!/usr/bin/env python3
"""Sweep cache_lines, cache_size (bytes/line), and ways with cachesim.

With no --trace, build and run microbench test on NEMU SoC and use its PC stream.
"""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
DEFAULT_OUT = HERE / "build/microbench-test"


def positive_list(text, option):
    try:
        values = [int(x) for x in text.split(",")]
    except ValueError as e:
        raise argparse.ArgumentTypeError(f"{option} expects comma-separated integers") from e
    if not values or any(x <= 0 for x in values) or len(values) != len(set(values)):
        raise argparse.ArgumentTypeError(f"{option} values must be positive and unique")
    return sorted(values)


def penalty_arg(text):
    try:
        size, cycles = text.split(":", 1)
        size, cycles = int(size), float(cycles)
    except ValueError as e:
        raise argparse.ArgumentTypeError("penalty must be CACHE_SIZE:CYCLES") from e
    if size <= 0 or cycles < 0:
        raise argparse.ArgumentTypeError("penalty size must be positive and cycles nonnegative")
    return size, cycles


def run(cmd, **kwargs):
    print("+", " ".join(str(x) for x in cmd), file=sys.stderr)
    subprocess.run([str(x) for x in cmd], check=True, **kwargs)


def prepare_microbench_trace(trace, log):
    env = dict(os.environ)
    env.setdefault("AM_HOME", str(ROOT / "abstract-machine"))
    env.setdefault("NEMU_HOME", str(ROOT / "nemu"))
    env.setdefault("NPC_HOME", str(ROOT / "npc"))
    env.setdefault("SIM_HOME", str(ROOT / "simenv"))
    image = ROOT / "am-kernels/benchmarks/microbench/build/microbench-riscv32e-SoC.bin"
    run(["make", "-C", ROOT / "npc/cachesim", "build/cachesim"], env=env)
    nemu = ROOT / "nemu/build/riscv32-nemu-interpreter"
    if not nemu.exists():
        run(["make", "-C", ROOT / "nemu", "-j", "git_commit="], env=env)
    run(["make", "-C", ROOT / "am-kernels/benchmarks/microbench",
         "ARCH=riscv32e-SoC", "mainargs=test", "git_commit=", "insert-arg"], env=env)
    trace.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w") as fp:
        run([nemu, "--soc", "--batch", f"--pc-trace={trace}", image],
            env=env, stdout=fp, stderr=subprocess.STDOUT)
    text = log.read_text(errors="replace")
    if "MicroBench PASS" not in text or "HIT GOOD TRAP" not in text:
        raise RuntimeError(f"microbench did not complete successfully; see {log}")


def perf_penalty(path):
    with path.open() as fp:
        ic = json.load(fp)["counters"]["IC"]
    misses, tmt = ic["miss_cnt"], ic["tmt_cyc"]
    if not isinstance(misses, int) or not isinstance(tmt, int) or misses <= 0 or tmt < 0:
        raise ValueError(f"cannot calibrate penalty from {path}: invalid miss_cnt/tmt_cyc")
    return tmt / misses


def format_float(value, digits=3):
    return "—" if value is None else f"{value:.{digits}f}"


def write_outputs(out, metadata, rows):
    out.mkdir(parents=True, exist_ok=True)
    columns = ["cache_lines", "cache_size_bytes", "ways", "sets", "capacity_bytes",
               "hit", "miss", "bypass", "miss_rate", "miss_penalty", "estimated_tmt_cycles"]
    with (out / "dse.csv").open("w", newline="") as fp:
        writer = csv.DictWriter(fp, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)
    with (out / "dse.json").open("w") as fp:
        json.dump({"metadata": metadata, "results": rows}, fp, indent=2)
        fp.write("\n")
    with (out / "dse.md").open("w") as fp:
        fp.write("# Icache DSE: microbench test\n\n")
        fp.write(f"Trace: `{metadata['trace']}`; accesses: {metadata['accesses']}; policy: RR.\n\n")
        fp.write("`cache_size` means bytes per cache line; capacity = cache_lines × cache_size. ")
        fp.write("A dash means that cache size has no calibrated miss penalty.\n\n")
        fp.write("## Best ways for each cache_lines/cache_size pair\n\n")
        fp.write("| cache_lines | cache_size (B) | best ways | capacity (B) | miss | miss rate | estimated TMT |\n")
        fp.write("| ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        pairs = sorted({(r["cache_lines"], r["cache_size_bytes"]) for r in rows})
        for line_count, size in pairs:
            candidates = [r for r in rows if r["cache_lines"] == line_count and
                          r["cache_size_bytes"] == size]
            best = min(candidates, key=lambda r: (r["miss"], r["ways"]))
            fp.write(f"| {line_count} | {size} | {best['ways']} | {best['capacity_bytes']} | "
                     f"{best['miss']} | {100*best['miss_rate']:.3f}% | "
                     f"{format_float(best['estimated_tmt_cycles'], 0)} |\n")
        fp.write("\n## All configurations\n\n")
        fp.write("| cache_lines | cache_size (B) | ways | sets | capacity (B) | hit | miss | bypass | miss rate | miss penalty | estimated TMT |\n")
        fp.write("| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n")
        for r in rows:
            fp.write(f"| {r['cache_lines']} | {r['cache_size_bytes']} | {r['ways']} | {r['sets']} | "
                     f"{r['capacity_bytes']} | {r['hit']} | {r['miss']} | {r['bypass']} | "
                     f"{100*r['miss_rate']:.3f}% | {format_float(r['miss_penalty'])} | "
                     f"{format_float(r['estimated_tmt_cycles'], 0)} |\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trace", type=Path,
                        help="use an existing PC trace instead of microbench test")
    parser.add_argument("--reuse-trace", action="store_true",
                        help="reuse the default microbench trace if it already exists")
    parser.add_argument("--cache-lines", default="8,16,32,64",
                        help="comma-separated total cache-line counts")
    parser.add_argument("--cache-sizes", default="4,8,16,32",
                        help="comma-separated bytes per cache line")
    parser.add_argument("--ways", default="1,2,4,8",
                        help="comma-separated associativities")
    parser.add_argument("--penalty", action="append", default=[], type=penalty_arg,
                        metavar="CACHE_SIZE:CYCLES", help="calibrated miss penalty; repeatable")
    parser.add_argument("--perf-json", type=Path,
                        help="derive the 4-byte miss penalty from a PERF_JSON=1 RTL report")
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()

    try:
        lines = positive_list(args.cache_lines, "--cache-lines")
        sizes = positive_list(args.cache_sizes, "--cache-sizes")
        ways = positive_list(args.ways, "--ways")
    except argparse.ArgumentTypeError as e:
        parser.error(str(e))
    out = args.output_dir.resolve()
    trace = args.trace.resolve() if args.trace else out / "microbench-test.pc"
    if args.trace:
        if not trace.is_file():
            parser.error(f"trace does not exist: {trace}")
        run(["make", "-C", HERE, "build/cachesim"])
    elif not (args.reuse_trace and trace.is_file()):
        prepare_microbench_trace(trace, out / "nemu.log")

    penalties = dict(args.penalty)
    perf = args.perf_json
    if perf is None:
        candidate = out / "baseline.perf.json"
        if candidate.is_file():
            perf = candidate
    if perf is not None:
        penalties.setdefault(4, perf_penalty(perf.resolve()))

    sim = HERE / "build/cachesim"
    rows = []
    accesses = None
    for size in sizes:
        for line_count in lines:
            for way_count in ways:
                sets = line_count // way_count if line_count % way_count == 0 else 0
                if way_count > line_count or sets == 0 or sets & (sets - 1):
                    continue
                cmd = [sim, "--json", "--block-size", str(size), "--lines", str(line_count),
                       "--ways", str(way_count)]
                penalty = penalties.get(size)
                if penalty is not None:
                    cmd += ["--miss-penalty", str(penalty)]
                cmd.append(trace)
                result = json.loads(subprocess.check_output([str(x) for x in cmd]))
                c = result["counters"]["IC"]
                accesses = c["inst_cnt"] if accesses is None else accesses
                if c["inst_cnt"] != accesses:
                    raise RuntimeError("cachesim returned inconsistent access counts")
                rows.append({
                    "cache_lines": line_count, "cache_size_bytes": size,
                    "ways": way_count, "sets": sets, "capacity_bytes": line_count * size,
                    "hit": c["hit_cnt"], "miss": c["miss_cnt"], "bypass": c["bypass_cnt"],
                    "miss_rate": result["miss_rate"], "miss_penalty": penalty,
                    "estimated_tmt_cycles": result["estimated_tmt_cycles"],
                })
    metadata = {"benchmark": "custom trace" if args.trace else "microbench test",
                "trace": str(trace), "accesses": accesses, "policy": "rr",
                "cacheable": "soc", "penalties_by_cache_size": penalties,
                "penalty_source": str(perf.resolve()) if perf is not None else None}
    write_outputs(out, metadata, rows)
    print(f"Wrote {len(rows)} configurations to {out / 'dse.md'}, dse.csv, and dse.json")


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError, KeyError, TypeError, ValueError, RuntimeError) as e:
        print(f"dse: {e}", file=sys.stderr)
        sys.exit(1)
