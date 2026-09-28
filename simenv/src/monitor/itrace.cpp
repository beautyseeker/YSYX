// =============================================================================
// itrace.cpp —— ITRACE 观察者 + 指令环缓冲（S3 从 execute() 迁出；S4 收拢所有权）
// -----------------------------------------------------------------------------
// S3 前：execute() 里 `#if SIM_ITRACE` 一块：反汇编当前退休指令 → 打印 → 填
// npc_state->logbuf → 压入指令环缓冲。S3 后整块搬到这里。
// S4：InstTracer 实例也从引擎搬到这里（观察者的私有成员），并接管两处原先由 monitor.cpp
// 直呼的入口——反汇编器初始化（on_init）与指令环 dump（on_report，看门狗/异常报告用）。
// 「引擎/监视器知道 ITRACE」这件事因此消失：SIM_ITRACE 的引用点只剩本文件、utils/disasm.cpp
// 与 monitor.cpp 欢迎信息里那行构建信息（`Instruction trace: ON/OFF`，只打印开关状态）。
//
// 它有两个副作用消费者，所以内容与调用顺序都不能动：
//   * npc_state->logbuf：监视点触发时打印的"最近一条指令"记录（watchpoint.cpp 读；注意
//     监视点在 ITRACE 之前被调用，故读到的是**上一条**退休指令的记录，这是 S3 前就有的
//     行为，见 core/Observer.hpp 的顺序说明）
//   * InstTracer 的指令环缓冲：看门狗报告与异常报告（on_report）
// =============================================================================
#include "core/Observer.hpp"
#include "Simlator.hpp"
#include "monitor/itrace.hpp"
#include "npc.h"

#if SIM_ITRACE

// 环缓冲初值全是 "empty"（S4 前这段在 Simlator.hpp 的 InstTracer 构造函数里）
InstTracer::InstTracer() {
    for (int i = 0; i < IRING_SIZE; ++i) {
        strncpy(iring_buf[i], "empty", sizeof(iring_buf[i]) - 1);
        iring_buf[i][sizeof(iring_buf[i]) - 1] = '\0';
    }
}

void InstTracer::push_irring(const char* log) {
    strncpy(iring_buf[iring_head], log, sizeof(iring_buf[0]) - 1);
    iring_buf[iring_head][sizeof(iring_buf[0]) - 1] = '\0';
    iring_head = (iring_head + 1) % IRING_SIZE;
}

void InstTracer::print_irring() {
    int idx = iring_head;
    printf(ANSI_FMT("--------------Instruction Ring Buffer (last %d instructions)-------------:\n",
    ANSI_FG_CYAN), IRING_SIZE);
    for (int i = 0; i < IRING_SIZE; ++i) {
        idx = (idx - 1 + IRING_SIZE) % IRING_SIZE;
        if (iring_buf[idx][0] != '\0') {
            Trace("Iring", ANSI_FG_YELLOW, "%s", iring_buf[idx]);
        }
    }
    printf(ANSI_FMT("--------------End of Instruction Ring Buffer-------------\n", ANSI_FG_CYAN));
}

namespace {

class ItraceObserver : public CommitObserver {
public:
    explicit ItraceObserver(Simlator &cpu) : cpu(cpu) {}

    // S4：原先由 monitor.cpp 在 init_sdb() 之后直呼 itracer->init_disasm()。位置不变
    // （Simlator::init_observers() 在那个点上转发），init_disasm() 会打印 capstone 路径。
    void on_init() override { tracer.init_disasm(); }

    // S4：原先由 print_watchdog_state() 里的 `#if SIM_ITRACE ... print_irring()` 直呼
    void on_report() override { tracer.print_irring(); }

    void on_commit(const CoreSnapshot &before) override {
        char asm_str[128];
        tracer.disassemble(asm_str, sizeof(asm_str), before.pc, (const uint8_t *)&before.inst, 4);
        auto &stat = cpu.get_statistic();
        // 先格式化到足够大的本地缓冲，再按 logbuf 的容量截断：写出的字节与 S3 前那句
        // snprintf(npc_state->logbuf, ...) 完全一致（snprintf 的截断 = 拷前 N-1 字节 + '\0'），
        // 但不会触发 gcc 的 -Wformat-truncation——它无法证明 %s（最多 127 字节）加上前缀能装进
        // 128 字节的 logbuf，于是告警；本地缓冲取 256 ≥ 最长前缀 + 127 + '\0'，可证明装得下。
        char line[256];
        snprintf(line, sizeof(line),
                 ANSI_FG_BLUE "[cycle=%lu] [inst_nr=%lu] [PC=0x%08x] inst: %08x %s\n" ANSI_NONE,
                 stat.cycle_nr, stat.inst_nr, before.pc, before.inst, asm_str);
        char *logbuf = cpu.get_npc_state().logbuf;
        strncpy(logbuf, line, sizeof(cpu.get_npc_state().logbuf) - 1);
        logbuf[sizeof(cpu.get_npc_state().logbuf) - 1] = '\0';
        printf("%s", logbuf);
        tracer.push_irring(logbuf);
    }

private:
    Simlator &cpu;
    InstTracer tracer;  // S4：ITRACE 的私有状态（S4 前挂在引擎上）
};

}  // namespace

std::unique_ptr<CommitObserver> make_itrace_observer(Simlator &cpu) {
    return std::unique_ptr<CommitObserver>(new ItraceObserver(cpu));
}

#else

std::unique_ptr<CommitObserver> make_itrace_observer(Simlator &) {
    return nullptr;  // make ITRACE=1 才有指令 trace
}

#endif
