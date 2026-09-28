#pragma once
// =============================================================================
// itrace.hpp —— ITRACE 的私有状态 + 观察者（S4：所有权从引擎收敛到这里）
// -----------------------------------------------------------------------------
// S3 已经把 ITRACE 的每拍行为搬进观察者，但 InstTracer 实例仍由引擎持有
// （Simlator.hpp 的成员 + NPC.cpp 的 new/delete + monitor.cpp 里 init_disasm/print_irring
// 两处直呼），属于「功能状态漏在引擎里」。S4 把它整体搬进本文件：
//   * InstTracer 的类型与实例都归 ITraceObserver 私有 → 引擎不再有 itracer 成员；
//   * 反汇编器初始化、指令环 dump 分别走观察者钩子 on_init() / on_report()
//     （见 core/Observer.hpp 的偏差 4/5）→ monitor.cpp 里不再出现 ITRACE 字样与 #if。
// 实现分散在 src/utils/disasm.cpp（capstone 绑定：init_disasm/disassemble）与
// src/monitor/itrace.cpp（环缓冲与观察者本体）。两者都按 SIM_ITRACE 编译，故本头在
// ITRACE 关闭时整体不存在：没有任何调用点（工厂 make_itrace_observer 返回 nullptr）。
// =============================================================================

#include "core/Observer.hpp"  // CommitObserver
#include "simconfig.h"

#if SIM_ITRACE

// 指令反汇编器 + 最近 N 条指令的环缓冲。
// S4 前定义在 Simlator.hpp 里（引擎头），S4 起只被 ITRACE 观察者使用。
class InstTracer {
public:
    static constexpr int IRING_SIZE = 16;

    InstTracer();  // 环缓冲填 "empty"

    void disassemble(char *asm_str, int asm_size, uint64_t pc, const uint8_t *code, int nbyte);
    void init_disasm();
    void push_irring(const char *log);
    void print_irring();

private:
    char iring_buf[IRING_SIZE][256];
    int iring_head = 0;
};

#endif  // SIM_ITRACE
