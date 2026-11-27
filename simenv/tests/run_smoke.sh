#!/usr/bin/env bash
# =============================================================================
# simenv 冒烟回归：双平台跑固定镜像，检查行为是否被重构破坏（每个阶段都跑）
#
# 用法:
#   simenv/tests/run_smoke.sh                     # 只跑（要求二进制已存在）
#   simenv/tests/run_smoke.sh --build             # 先编译两平台二进制再跑（含 T6：校验二进制确实比源码新）
#   simenv/tests/run_smoke.sh --no-nemu-config    # T1: 临时移走 nemu 的 autoconf.h 后用
#                                                 #     全新目录编译+跑通（宏解耦验收，见 README §5.3）
#   SMOKE_SLOW=1 simenv/tests/run_smoke.sh        # 额外跑 SoC 的 amtest（含 video，很慢）
#
# 说明：故意不走 `make ... sim`，避免触发 ysyx tracer 自动提交。
# =============================================================================
set -u

WB="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# 二进制/镜像目录（S5 起仿真器构建脚本在 simenv/，产物在 simenv/build/<PLATFORM><VARIANT>/）
BIN_NPC="$WB/simenv/build/npc/sim_TopNPC"
BIN_SOC="$WB/simenv/build/SoC/sim_ysyxSoCFull"
CPU_BIN_DIR="$WB/am-kernels/tests/cpu-tests/build"
AM_BIN_DIR="$WB/am-kernels/tests/am-tests/build"
TIMEOUT="${TIMEOUT:-180}"
TMP="$(mktemp -d)"

pass=0
fail=0

build() {
  # PERF=1 是必须的：BIN_NPC/BIN_SOC 这两个路径（build/npc、build/SoC）就是 PERF=1 的产物目录，
  # 不带 PERF=1 时 make 算出的目标是 build/npc-noperf/... → 目标不匹配 → "无需做任何事" 静默假通过。
  make -C "$WB/simenv" ARCH=riscv32e-npc PERF=1 "$BIN_NPC" || return 1
  make -C "$WB/simenv" ARCH=riscv32e-SoC PERF=1 "$BIN_SOC" || return 1
}

# T1（README §5.3 黄金判据）：在 nemu 的 autoconf.h 缺席的情况下，用独立 BUILD_DIR 从零
# 编译两平台（独立目录是为了不复用旧 .o，否则测不出"编译期依赖"是否真的断了）。
build_without_nemu_config() {
  BIN_NPC="$WB/simenv/build/npc-t1/sim_TopNPC"
  BIN_SOC="$WB/simenv/build/SoC-t1/sim_ysyxSoCFull"
  make -C "$WB/simenv" ARCH=riscv32e-npc PERF=1 BUILD_DIR="$WB/simenv/build/npc-t1" "$BIN_NPC" || return 1
  make -C "$WB/simenv" ARCH=riscv32e-SoC PERF=1 BUILD_DIR="$WB/simenv/build/SoC-t1" "$BIN_SOC" || return 1
}

# T2（README §5.3）：simenv 源码里不应再有被当作宏使用的 NEMU CONFIG_*（注释里对历史的说明不算）
t2_check() {
  echo "==> T2: simenv 代码中不出现 NEMU 的 CONFIG_* 宏"
  local hits
  hits="$(grep -rnE '\bCONFIG_[A-Za-z0-9_]+' \
            "$WB/simenv/include" "$WB/simenv/src" "$WB/simenv/sim_main.cpp" 2>/dev/null \
          | grep -vE ':[0-9]+:[[:space:]]*(//|\*)' || true)"
  if [ -n "$hits" ]; then
    echo "[FAIL] T2: 仍有 CONFIG_* 被当宏使用："
    printf '%s\n' "$hits" | sed 's/^/    | /'
    fail=$((fail + 1))
  else
    echo "[PASS] T2: 只剩注释里对 NEMU 历史的说明"
    pass=$((pass + 1))
  fi
}

# T6（防"静默不重建"）：--build 之后要求二进制**确实比所有输入源码新**。
# 输入集 = $(SIM_BIN) 的真实前提（simenv/Makefile 的 VSRCS + SIM_MAIN + SIM_SRCS + SIM_HDRS），
# 故意不含 README/测试脚本，否则"改了文档但没重编"会假失败；SoC 另按 simenv/Makefile 的
# VSRC_DIR/SOC_HOME 多两个 RTL 目录、并排除 NPC 本地仿真壳/外设；两个平台都还要排除
# **对方**的适配器文件（src/platform/npc.cpp、src/platform/SoC.cpp 按 $(PLATFORM) 二选一编译）。
# 踩过一次：BUILD_DIR 里混进空格（FEATURE_VARIANT 用了 "\"+换行）→ make 认不出目标 →
# 一路"无需做任何事"，冒烟跑的还是旧二进制。
t6_one() {
  local plat="$1" bin="$2" hits other
  local -a srcs=("$WB/simenv/src" "$WB/simenv/include" "$WB/simenv/sim_main.cpp"
                 "$WB/npc/vsrc/core") excl=()
  if [ "$plat" = "SoC" ]; then
    srcs+=("$WB/ysyxSoC/perip" "$WB/ysyxSoC/build")
    other=npc
    excl=(! -name TopNPC.sv ! -name RAM.sv ! -name UART.sv ! -name Xbar.sv ! -name SimpleBus_if.sv)
  else
    other=SoC
  fi
  # 另一个平台的适配器文件不进本平台编译列表（见上）
  excl+=(! -path "$WB/simenv/src/platform/$other.cpp")
  if [ ! -f "$bin" ]; then
    echo "[FAIL] T6: 二进制不存在: $bin"
    return 1
  fi
  hits="$(find "${srcs[@]}" -type f -newer "$bin" "${excl[@]}" 2>/dev/null | head -3)"
  if [ -n "$hits" ]; then
    echo "[FAIL] T6: $bin 比源码旧（本次并没有真的编译）："
    printf '%s\n' "$hits" | sed 's/^/    | 更新的文件: /'
    echo "    （多半是 BUILD_DIR/BUILD_VARIANT 里混进了空格；npc/Makefile 已加防呆。）"
    echo "     若只是 touch 过 RTL 而内容没变，verilator 按内容指纹判定不必重建，属正常：改内容或动一下 C++ 源即可）"
    return 1
  fi
  return 0
}

t6_freshness_check() {
  echo "==> T6: 二进制确实比源码新（防 make 静默不重建）"
  if t6_one npc "$BIN_NPC" && t6_one SoC "$BIN_SOC"; then
    echo "[PASS] T6: npc / SoC 二进制都比源码新"
    pass=$((pass + 1))
  else
    fail=$((fail + 1))
  fi
}

# T7（S3 验收 + T1 加固，README §3.3/§6）：每拍功能（difftest / 监视点 / trace / 看门狗）必须
# 由观察者承担，不许再回到引擎主循环里。判据四条：
#   1) 引擎文件里不再调用这些功能的每拍入口（difftest_step / wp_scan_wp / print_watchdog_state
#      / 反汇编与 trace 入队）
#   2) 引擎文件里不再有 SIM_DIFFTEST / SIM_WATCHPOINT，**也不再有 SIM_*TRACE**（T1 红线 1：
#      trace 的开关只决定"有没有人来 record"，引擎不认识它）
#   3) 观察者装配处（src/core/observers.cpp）四个工厂都在——防止"顺手注释掉一个还没人发现"
#   4) T1（决策 #11）：旧 ITRACE 私有环（InstTracer / iring_buf / IRING_SIZE / push_irring /
#      print_irring / monitor/itrace.hpp）已整体删除，且不许以任何形式回流
# 注1：修过一次"静默假通过"：原先 grep 的目标是 `$WB/simenv/src/NPC.cpp`（已改名 Simulator.cpp），
#      加 2>/dev/null 把"文件不存在"吞掉 → hits 恒为空 → 这条检查永远 PASS。
# 注2：还修过一次"注释行没被过滤"：原先用 `grep -vE ':[0-9]+:[[:space:]]*(//|\*)'` 去注释，这个式子
#      只在 `grep -rn`（输出带 `文件:行号:` 前缀）时成立；对**单文件** grep 的行号前缀是 `214:`
#      （前面没有冒号）→ 注释行从来不被过滤 → 注释里提一句旧名字就假 FAIL。现在统一改成
#      "先用 sed 剥掉注释（`/*...*/` 与 `//`），再 grep"，两种形式都对。
t7_check() {
  echo "==> T7: 引擎里没有每拍功能代码（difftest/监视点/trace/看门狗 = 观察者）"
  local strip='s@/\*([^*]|\*[^/])*\*/@@g; s@//.*$@@'
  local hits legacy
  # T2/T3 起：M/D/E 的记录入口（mtrace_* / dtrace_* / trace_event）也不许出现在引擎里 ——
  # 事件驱动的那几类各自的归属点见 docs/Trace_guide.md §2.2（平台 DPI 外壳 / 各诊断点）
  hits="$(sed -E "$strip" "$WB/simenv/src/Simulator.cpp" 2>/dev/null \
          | grep -nE 'difftest_step|wp_scan_wp|print_watchdog_state|trace_disassemble|trace_init_disasm|tracer\.record|mtrace_mem_read|mtrace_mem_write|mtrace_dbg_read|mtrace_dbg_write|dtrace_mmio_write|trace_event|#if SIM_(DIFFTEST|WATCHPOINT|ITRACE|MTRACE|DTRACE|FTRACE)' || true)"
  legacy="$(grep -rlE 'InstTracer|iring_buf|IRING_SIZE|push_irring|print_irring|monitor/itrace\.hpp' \
              "$WB/simenv/src" "$WB/simenv/include" 2>/dev/null \
            | while IFS= read -r f; do
                sed -E "$strip" "$f" | grep -nE 'InstTracer|iring_buf|IRING_SIZE|push_irring|print_irring|monitor/itrace\.hpp' | sed "s|^|$f:|"
              done || true)"
  local missing=""
  for f in make_watchdog_observer make_difftest_observer make_watchpoint_observer make_itrace_observer make_perf_observer; do
    grep -q "$f" "$WB/simenv/src/core/observers.cpp" 2>/dev/null || missing="$missing $f"
  done
  if [ -n "$hits" ] || [ -n "$legacy" ] || [ -n "$missing" ]; then
    echo "[FAIL] T7: 引擎里仍有每拍功能代码 / 旧 ITRACE 环回流 / 装配处缺少工厂："
    [ -n "$hits" ] && printf '%s\n' "$hits" | sed 's/^/    | 引擎残留: /'
    [ -n "$legacy" ] && printf '%s\n' "$legacy" | sed 's/^/    | 旧实现回流: /'
    [ -n "$missing" ] && echo "    | 装配处缺少:$missing"
    fail=$((fail + 1))
  else
    echo "[PASS] T7: 引擎零每拍功能代码（含零 #if SIM_*TRACE），旧 ITRACE 环已删净，五个观察者都在 src/core/observers.cpp 装配"
    pass=$((pass + 1))
  fi
}

# T8（P1/P2 验收）：性能产物必须"给人看 + 给机器读"两用，且恒等式一条不挂。
# 用 npc/dummy 一条镜像（最快）覆盖四件事：① 文本 21 条恒等式全 PASS；② JSON 可解析且键齐；
# ③ PERF_SNAP=0 时没有 series（= P1 schema 完全一致）；④ 有 SNAP 时 series 逐窗递增且校验仍全 PASS。
t8_check() {
  local img="$CPU_BIN_DIR/dummy-riscv32e-npc.bin" bin="$BIN_NPC"
  if [ ! -f "$bin" ] || [ ! -f "$img" ]; then
    echo "[FAIL] T8: 缺二进制或镜像（$bin / $img）"
    fail=$((fail + 1))
    return
  fi
  local npf="$TMP/t8-nosnap.perf" spf="$TMP/t8-snap.perf" bad="" rc1=0 rc2=0
  # PERF_FILE 是环境变量；PERF_* 是程序参数（且必须排在镜像之前，见 README §运行期参数）
  PERF_FILE="$npf" timeout "$TIMEOUT" "$bin" --batch PERF_JSON=1 PERF_SNAP=0 "$img" >"$TMP/t8-a.log" 2>&1 || rc1=$?
  PERF_FILE="$spf" timeout "$TIMEOUT" "$bin" --batch PERF_JSON=1 PERF_SNAP=250 PERF_CHECK_EXIT=1 "$img" >"$TMP/t8-b.log" 2>&1 || rc2=$?

  local np nf
  np="$(grep -c '^  \[PASS\]' "$npf" 2>/dev/null || true)"
  nf="$(grep -c '^  \[FAIL\]' "$npf" 2>/dev/null || true)"
  [ "$np" = 21 ] && [ "$nf" = 0 ] || bad="$bad 恒等式应 21 PASS / 0 FAIL，实际 $np / $nf;"
  [ "$rc1" = 0 ] || bad="$bad 常规运行退出码 $rc1（应为 0）;"

  if ! python3 - "$npf.json" "$spf.json" >"$TMP/t8-json.log" 2>&1 <<'PY'
import json, sys
a = json.load(open(sys.argv[1]))          # PERF_SNAP=0：默认 schema
b = json.load(open(sys.argv[2]))          # PERF_SNAP=250：带 ROI 序列
err = []
for k in ("abi", "isa", "platform", "program", "totals", "counters", "instruction_mix", "derived", "checks"):
    if k not in a:
        err.append("缺键 " + k)
for report in (a, b):
    measurement = report.get("measurement", {})
    if (measurement.get("schema") != 1
            or measurement.get("window") != "reset_release_to_exit"
            or measurement.get("cycles") != report["totals"]["cycles"]
            or measurement.get("retired_instructions") != report["totals"]["insts"]):
        err.append("引擎与 RTL 的统计窗口 / 计数不一致")
if a.get("abi") != 3:
    err.append("abi 不是 3")
if "ic_tmt" not in a["derived"] or "ic_tmt_per_kinst" not in a["derived"]:
    err.append("derived 缺 ic_tmt / ic_tmt_per_kinst")
if len(a["checks"]) != 21 or not all(c["ok"] for c in a["checks"]):
    err.append("默认 JSON 的 checks 不是 21 条全 ok")
if "series" in a:
    err.append("PERF_SNAP=0 仍写了 series")
s = b.get("series")
if not s or len(s) < 2:
    err.append("PERF_SNAP=250 的 series 少于 2 个窗口")
else:
    if s[0]["cycle"] <= 0 or any(y["cycle"] <= x["cycle"] for x, y in zip(s, s[1:])):
        err.append("series 的 cycle 未递增")
    if ("counters" in s[-1] or "IFU" not in s[-1] or "hist_fetch_b1" not in s[-1]["IFU"]
            or "LSU" not in s[-1] or "IC" not in s[-1] or "hist_axi_b1" not in s[-1]["IC"]):
        err.append("series 项的结构不是 {cycle,window,cycles,insts,ipc,cpi,IFU,LSU,IC}")
if len(b["checks"]) != 21 or not all(c["ok"] for c in b["checks"]):
    err.append("SNAP 运行下 checks 有 FAIL")
print("; ".join(err) if err else "ok")
sys.exit(1 if err else 0)
PY
  then bad="$bad JSON: $(cat "$TMP/t8-json.log");"; fi
  [ "$rc2" = 0 ] || bad="$bad PERF_CHECK_EXIT=1 且校验全过却返回 $rc2;"

  if [ -n "$bad" ]; then
    echo "[FAIL] T8: 性能报告/JSON 契约不满足：$bad"
    fail=$((fail + 1))
  else
    echo "[PASS] T8: 文本 21 条恒等式全 PASS；JSON 键齐（PERF_SNAP=0 无 series）；SNAP=250 的 series 逐窗递增；PERF_CHECK_EXIT=1 → rc=0"
    pass=$((pass + 1))
  fi
}

# run_one <用例名> <二进制> <镜像> <期望: GOOD|BAD> [超时秒]
run_one() {
  local name="$1" bin="$2" img="$3" want="$4" tmo="${5:-$TIMEOUT}"
  if [ ! -f "$bin" ]; then
    echo "[SKIP] $name: 二进制不存在 $bin（先跑 --build）"
    fail=$((fail + 1))
    return
  fi
  if [ ! -f "$img" ]; then
    echo "[SKIP] $name: 镜像不存在 $img"
    return
  fi
  local out="$TMP/$name.log" rc=0 got=""
  timeout "$tmo" env VCD_FILE="$TMP/$name.vcd" PERF_FILE="$TMP/$name.perf" \
    "$bin" --batch "$img" >"$out" 2>&1 || rc=$?
  grep -q 'HIT A GOOD TRAP!' "$out" && got=GOOD
  grep -q 'HIT A BAD TRAP!' "$out" && got=BAD
  if [ "$got" = "$want" ]; then
    echo "[PASS] $name ($want)"
    pass=$((pass + 1))
  else
    echo "[FAIL] $name: 期望 $want，实际 '${got:-无 trap 输出}' rc=$rc"
    cp "$out" "/tmp/smoke_$name.log" 2>/dev/null
    tail -20 "$out" | sed 's/^/    | /'
    echo "    (完整日志: /tmp/smoke_$name.log)"
    fail=$((fail + 1))
  fi
}

build_first=0
no_nemu_config=0
for arg in "$@"; do
  case "$arg" in
    --build)          build_first=1 ;;
    --no-nemu-config) no_nemu_config=1; build_first=1 ;;
    -h|--help)        sed -n '2,12p' "$0"; exit 0 ;;
    *) echo "未知参数: $arg（支持 --build / --no-nemu-config）"; exit 2 ;;
  esac
done

# T1 前置：把 nemu 的 Kconfig 产物藏起来（退出时无条件还原）
AC_FILE="$WB/nemu/include/generated/autoconf.h"
if [ "$no_nemu_config" = 1 ]; then
  if [ -f "$AC_FILE" ]; then
    mv "$AC_FILE" "$TMP/autoconf.h.hidden"
    trap 'mv "$TMP/autoconf.h.hidden" "$AC_FILE" 2>/dev/null || true' EXIT
    echo "==> T1: 已临时移走 nemu/include/generated/autoconf.h（退出时自动还原）"
  else
    echo "==> T1: nemu 的 autoconf.h 本就不存在，直接验证"
  fi
fi

if [ "$build_first" = 1 ]; then
  echo "==> 先构建双平台二进制"
  if [ "$no_nemu_config" = 1 ]; then
    build_without_nemu_config || { echo "T1 构建失败：仍依赖 NEMU 的 autoconf.h"; exit 1; }
    echo "==> T1: 无 autoconf.h 全新编译通过（npc-t1 / SoC-t1）"
  else
    build || { echo "构建失败"; exit 1; }
  fi
  t6_freshness_check
fi

t2_check
t7_check
t8_check

echo "==> npc 平台（cpu-tests）"
for t in dummy sum fib crc32 mersenne prime; do
  run_one "npc-$t" "$BIN_NPC" "$CPU_BIN_DIR/$t-riscv32e-npc.bin" GOOD
done

echo "==> SoC 平台（cpu-tests）"
# 注：crc32 在 SoC 上 HIT A BAD TRAP 是**搬家前就存在**的问题（2026-09-27 用搬家前的
#     npc/build/soc/sim_ysyxSoCFull 复现，inst/cycles 完全一致），与本目录重构无关，暂不入冒烟集。
for t in dummy sum fib mersenne prime; do
  run_one "soc-$t" "$BIN_SOC" "$CPU_BIN_DIR/$t-riscv32e-SoC.bin" GOOD
done

# am-tests 含 video 用例（SoC 上 FPS≈1），很慢，默认不跑：SMOKE_SLOW=1 时启用
if [ "${SMOKE_SLOW:-0}" = "1" ]; then
  echo "==> SoC 平台（am-tests，慢用例）"
  run_one "soc-amtest" "$BIN_SOC" "$AM_BIN_DIR/amtest-riscv32e-SoC.bin" GOOD 900
fi

echo "==> 汇总: PASS=$pass FAIL=$fail"
[ "$fail" -eq 0 ]
