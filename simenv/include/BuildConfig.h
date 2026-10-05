#pragma once
// =============================================================================
// simenv 编译期配置
// =============================================================================

// ---------- 1. 功能开关（默认值；Makefile 可覆盖）----------
#ifndef SIM_WAVE
#define SIM_WAVE 0        // dump FST 波形（make TRACE=1）
#endif
#ifndef SIM_PERF
#define SIM_PERF 0        // RTL 性能计数器报告，结束写 PERF_FILE（make PERF=0 关闭）
#endif
#ifndef SIM_ITRACE
#define SIM_ITRACE 0      // 指令环缓冲 + 指令 trace（make ITRACE=1）
#endif
#ifndef SIM_MTRACE
#define SIM_MTRACE 0      // 访存 trace（make MTRACE=1）
#endif
#ifndef SIM_DTRACE
#define SIM_DTRACE 0      // 设备 trace（make DTRACE=1）
#endif
#ifndef SIM_FTRACE
#define SIM_FTRACE 0      // 函数 trace（make FTRACE=1）
#endif
#ifndef SIM_DIFFTEST
#define SIM_DIFFTEST 0    // 与参考实现差分测试（make DIFFTEST=1，需 --diff=REF_SO）
#endif
#ifndef SIM_WATCHPOINT
#define SIM_WATCHPOINT 0  // sdb 监视点（make WATCHPOINT=1）
#endif
#ifndef SIM_EXPR_TEST
#define SIM_EXPR_TEST 0   // 表达式随机测试（make EXPR_TEST=1）
#endif
#ifndef SIM_RT_CHECK
#define SIM_RT_CHECK 1    // 运行期自检：越界访存/非法 len 直接 assert（make RT_CHECK=0 关闭）
#endif

// ---------- 2. 平台地址空间（由 npc/Makefile 的 PLATFORM_CFLAGS 选择）----------
#if defined(PLATFORM_NPC)
// NPC主机侧 pmem 就是核的 RAM（RTL 经 DPI npc_pmem_read/write 访问同一份）
#define SIM_MBASE 0x80000000u
#define SIM_MSIZE 0x08000000u
#define SIM_PC_RESET_OFFSET 0x0u
#elif defined(PLATFORM_SOC)
// ysyxSoCFull：0x80000000 是主机侧镜像，只给 sdb / DiffTest 读（真实 DRAM 在 RTL 内）
#define SIM_MBASE 0x80000000u
#define SIM_MSIZE 0x08000000u
#define SIM_PC_RESET_OFFSET 0x0u
#else
#error "PLATFORM CFLAGS must be defined by Makefile (-DPLATFORM_NPC / -DPLATFORM_SOC)"
#endif

// ---------- 3. ISA 参数 ----------
// 当前只支持 riscv32e（16 个通用寄存器，见 isa.h 的 NR_GPR）。将来若接 RV32I，把 SIM_RVE 改 0。
#define SIM_RVE 1
#define SIM_ISA64 0

#ifndef TRACE_RING
#define TRACE_RING 1024
#endif

#ifndef SIM_BIN_DIR
#define SIM_BIN_DIR ""
#endif
