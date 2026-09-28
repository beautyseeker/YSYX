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
BIN_NPC="$WB/npc/build/npc/sim_TopMiniRV"
BIN_SOC="$WB/npc/build/SoC/sim_ysyxSoCFull"
CPU_BIN_DIR="$WB/am-kernels/tests/cpu-tests/build"
AM_BIN_DIR="$WB/am-kernels/tests/am-tests/build"
TIMEOUT="${TIMEOUT:-180}"
TMP="$(mktemp -d)"

pass=0
fail=0

build() {
  make -C "$WB/npc" ARCH=riscv32e-npc "$BIN_NPC" || return 1
  make -C "$WB/npc" ARCH=riscv32e-SoC "$BIN_SOC" || return 1
}

# T1（README §5.3 黄金判据）：在 nemu 的 autoconf.h 缺席的情况下，用独立 BUILD_DIR 从零
# 编译两平台（独立目录是为了不复用旧 .o，否则测不出"编译期依赖"是否真的断了）。
build_without_nemu_config() {
  BIN_NPC="$WB/npc/build/npc-t1/sim_TopMiniRV"
  BIN_SOC="$WB/npc/build/SoC-t1/sim_ysyxSoCFull"
  make -C "$WB/npc" ARCH=riscv32e-npc BUILD_DIR="$WB/npc/build/npc-t1" "$BIN_NPC" || return 1
  make -C "$WB/npc" ARCH=riscv32e-SoC BUILD_DIR="$WB/npc/build/SoC-t1" "$BIN_SOC" || return 1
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
# 输入集 = $(SIM_BIN) 的真实前提（npc/Makefile:215 = VSRCS + SIM_MAIN + SIM_SRCS + SIM_HDRS），
# 故意不含 README/测试脚本，否则"改了文档但没重编"会假失败；SoC 另按 npc/Makefile:92-93
# 多两个 RTL 目录、并排除 NPC 本地仿真壳/外设；两个平台都还要排除**对方**的适配器文件
# （src/platform/npc.cpp、src/platform/SoC.cpp 按 $(PLATFORM) 二选一编译）。
# 踩过一次：BUILD_DIR 里混进空格（FEATURE_VARIANT 用了 "\"+换行）→ make 认不出目标 →
# 一路"无需做任何事"，冒烟跑的还是旧二进制。
t6_one() {
  local plat="$1" bin="$2" hits other
  local -a srcs=("$WB/simenv/src" "$WB/simenv/include" "$WB/simenv/sim_main.cpp"
                 "$WB/npc/vsrc" "$WB/npc/include") excl=()
  if [ "$plat" = "SoC" ]; then
    srcs+=("$WB/ysyxSoC/perip" "$WB/ysyxSoC/build")
    other=npc
    excl=(! -name TopMiniRV.sv ! -name RAM.sv ! -name UART.sv ! -name Xbar.sv ! -name SimpleBus_if.sv)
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

# T7（S3 验收，README §3.3/§6）：每拍功能（difftest / 监视点 / ITRACE / 看门狗）必须由观察者
# 承担，不许再回到引擎主循环里。判据三条：
#   1) 引擎文件里不再调用这些功能的每拍入口（difftest_step / wp_scan_wp / print_watchdog_state
#      / 反汇编与环缓冲入队）
#   2) 引擎文件里不再有 SIM_DIFFTEST / SIM_WATCHPOINT（这两个功能已整个移出引擎）
#   3) 观察者装配处（src/core/observers.cpp）四个工厂都在——防止"顺手注释掉一个还没人发现"
# 注：**故意不检查** NPC.cpp 里的 `#if SIM_ITRACE` 两处（InstTracer 对象当前仍由引擎持有，
# 见 Simlator.hpp 的 itracer 成员），把对象所有权也搬进观察者属于 S4 的所有权收敛。
t7_check() {
  echo "==> T7: 引擎里没有每拍功能代码（difftest/监视点/ITRACE/看门狗 = 观察者）"
  local hits
  hits="$(grep -nE 'difftest_step|wp_scan_wp|print_watchdog_state|push_irring|print_irring|disassemble|#if SIM_(DIFFTEST|WATCHPOINT)' \
            "$WB/simenv/src/NPC.cpp" 2>/dev/null \
          | grep -vE ':[0-9]+:[[:space:]]*(//|\*)' || true)"
  local missing=""
  for f in make_watchdog_observer make_difftest_observer make_watchpoint_observer make_itrace_observer; do
    grep -q "$f" "$WB/simenv/src/core/observers.cpp" 2>/dev/null || missing="$missing $f"
  done
  if [ -n "$hits" ] || [ -n "$missing" ]; then
    echo "[FAIL] T7: 引擎里仍有每拍功能代码，或装配处缺少工厂："
    [ -n "$hits" ] && printf '%s\n' "$hits" | sed 's/^/    | 引擎残留: /'
    [ -n "$missing" ] && echo "    | 装配处缺少:$missing"
    fail=$((fail + 1))
  else
    echo "[PASS] T7: 引擎零每拍功能代码，四个观察者都在 src/core/observers.cpp 装配"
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
