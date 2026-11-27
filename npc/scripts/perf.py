#!/usr/bin/env python3
"""固定运行 SoC microbench test，把性能数据追加到 simenv/perf_record.tsv。"""
import csv
from datetime import datetime
import json
import os
from pathlib import Path
import subprocess
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / "simenv"


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def main():
    # 1. 使用本工作区的工程路径。
    for name, folder in {
        "AM_HOME": "abstract-machine", "NPC_HOME": "npc", "SIM_HOME": "simenv",
        "SOC_HOME": "ysyxSoC", "NEMU_HOME": "nemu", "NVBOARD_HOME": "nvboard",
    }.items():
        os.environ[name] = str(ROOT / folder)
    os.environ["SDL_VIDEODRIVER"] = "dummy"

    now = datetime.now(ZoneInfo("Asia/Shanghai"))
    commit = git("rev-parse", "HEAD")
    dirty = bool(git("status", "--porcelain", "--", ".",
                     ":(exclude)simenv/perf_record.tsv", ":(exclude)simenv/perf_runs"))
    out = SIM / "perf_runs" / now.strftime("%Y%m%d-%H%M%S-%f")
    out.mkdir(parents=True)

    # 2. 构建固定基准和仿真器，复用现有构建目录，不调用会自动提交的 sim/run。
    benchmark = ROOT / "am-kernels/benchmarks/microbench"
    image = benchmark / "build/microbench-riscv32e-SoC.bin"
    simulator = SIM / "build/SoC/sim_ysyxSoCFull"
    run("make", "-C", benchmark, "ARCH=riscv32e-SoC", "mainargs=test",
        "git_commit=", "insert-arg")
    run("make", "-C", SIM, "ARCH=riscv32e-SoC", "PERF=1", "TRACE=0", simulator)

    # 3. 运行并保留日志、原始性能报告；运行失败则不会执行后面的追加。
    os.environ["PERF_FILE"] = str(out / "report.perf")
    with (out / "simulation.log").open("w") as log:
        subprocess.run([str(simulator), "--batch", str(image), "PERF_JSON=1",
                        "PERF_CHECK_EXIT=1", "PERF_SNAP=0", "CYCLES=200000000"],
                       cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True)
    log = (out / "simulation.log").read_text()
    if "MicroBench PASS" not in log or "HIT A GOOD TRAP!" not in log:
        raise SystemExit(f"评估未成功，查看 {out / 'simulation.log'}")
    report = json.loads((out / "report.perf.json").read_text())
    measurement, totals = report["measurement"], report["totals"]
    cycles, insts = measurement["cycles"], measurement["retired_instructions"]
    if cycles != totals["cycles"] or insts != totals["insts"]:
        raise SystemExit("引擎与 RTL 计数不一致，不写入性能记录")

    # 4. 对当前 CPU 综合并做 STA。每次使用新目录，避免读到旧报告。
    rtl = [SIM / "include/defs_pkg.sv", *sorted((ROOT / "npc/vsrc/core").glob("*.sv"))]
    synth = out / "synthesis"
    # 本机支持 slang 的 Yosys 安装在 oss-cad-suite；仅对综合进程设置 PATH。
    tool_bin = Path.home() / "Downloads/oss-cad-suite/bin"
    with (out / "synthesis.log").open("w") as log:
        subprocess.run([
            "make", "-C", str(ROOT / "yosys-sta"), "sta", "DESIGN=ysyx_26020061",
            "USE_SLANG=1", "CLK_PORT_NAME=clock", "CLK_FREQ_MHZ=300", "SYNTH_STRATEGY=DELAY 1",
            f"O={synth}", f"RTL_FILES={' '.join(str(path) for path in rtl)}",
        ], cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True,
            env={**os.environ, "PATH": f"{tool_bin}:{os.environ['PATH']}"})
    result = synth / "ysyx_26020061-300MHz"
    if "Found and reported 0 problems." not in (result / "synth_check.txt").read_text():
        raise SystemExit(f"综合检查未通过，查看 {result / 'synth_check.txt'}")
    area = None
    for line in (result / "synth_stat.txt").read_text().splitlines():
        if "Chip area for module" in line:
            area = float(line.rsplit(":", 1)[1])
    setup_paths = []
    for line in (result / "ysyx_26020061.rpt").read_text().splitlines():
        fields = [field.strip() for field in line.split("|")]
        if len(fields) == 10 and fields[2] == "core_clock" and fields[3] == "max":
            setup_paths.append((float(fields[7]), float(fields[8])))  # Slack, Freq(MHz)
    if area is None or area <= 0 or not setup_paths:
        raise SystemExit(f"未读到有效的面积或时序结果，查看 {result}")
    _, frequency = min(setup_paths)  # 取 Slack 最差的 setup 路径，而非目标频率 500 MHz。
    if frequency <= 0:
        raise SystemExit(f"频率结果无效，查看 {result}")

    # 5. 一处定义列名和取值。以后增删栏目只改这个字典，旧表需同步调整表头。
    ic = report["counters"]["IC"]
    derived = report["derived"]
    row = {
        "time": now.isoformat(timespec="minutes"),
        "ipc": f"{insts / cycles:.6f}",
        "synth_fmax_mhz": f"{frequency:.3f}", "synth_area_um2": f"{area:.3f}",
        "cycles": cycles,
        "ic_hit_rate_pct": f"{derived['ic_hit_rate']:.2f}",
        "ic_amat_cycles": f"{derived['ic_amat']:.2f}",
        "ic_tmt_cycles": ic["tmt_cyc"], "ic_bypass": ic["bypass_cnt"],
        "retired_instructions": insts, "program": "microbench-test",
        "config": "soc-microbench-test-v1", "dirty": int(dirty), "commit": commit,
        "artifacts": str(out.relative_to(SIM)), "notes": "",
    }
    record = SIM / "perf_record.tsv"
    with record.open("a+", newline="") as fp:
        fp.seek(0)
        header = next(csv.reader(fp, delimiter="\t"), None)
        if header is not None and header != list(row):
            raise SystemExit("记录表头不匹配，请先调整旧表；已有记录未修改")
        fp.seek(0, os.SEEK_END)
        writer = csv.DictWriter(fp, fieldnames=row, delimiter="\t", lineterminator="\n")
        if header is None:
            writer.writeheader()
        writer.writerow(row)
    print(f"已追加到 {record}：cycles={cycles}, insts={insts}, IPC={row['ipc']}, dirty={int(dirty)}")
    print(f"综合频率估计：{frequency:.3f} MHz，标准单元面积：{area:.3f} μm²")


if __name__ == "__main__":
    main()
