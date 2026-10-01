// =============================================================================
// itrace.cpp —— ITRACE 观察者（T1：接统一 trace 环，见 docs/Trace_design.md §10.1）

// =============================================================================
#include "core/Observer.hpp"
#include "core/Trace.hpp"
#include "Simlator.hpp"
#include "npc.h"
#include "isa.h"

#include <inttypes.h>

#if SIM_ITRACE

namespace {

class ItraceObserver : public CommitObserver {
public:
    explicit ItraceObserver(Simlator &cpu) : cpu(cpu) {}

    // S4：原先由 monitor.cpp 在 init_sdb() 之后直呼 itracer->init_disasm()。位置不变
    // （Simlator::init_observers() 在那个点上转发），它会打印 capstone 的 so 路径。
    void on_init() override { trace_init_disasm(); }

    void on_commit(const CoreSnapshot &before) override {
        char asm_str[128];
        trace_disassemble(asm_str, sizeof(asm_str), before.pc, (const uint8_t *)&before.inst, 4);
        auto &stat = cpu.get_statistic();
        char line[256];
        snprintf(line, sizeof(line),
                 ANSI_FG_BLUE "[cycle=%lu] [inst_nr=%lu] [PC=0x%08x] inst: %08x %s\n" ANSI_NONE,
                 stat.cycle_nr, stat.inst_nr, before.pc, before.inst, asm_str);
        NPC_State &st = cpu.get_npc_state();
        strncpy(st.logbuf, line, sizeof(st.logbuf) - 1);
        st.logbuf[sizeof(st.logbuf) - 1] = '\0';

        Tracer &tr = cpu.get_tracer();
        if (!tr.wanted(TRACE_I, stat.cycle_nr, stat.inst_nr, before.pc)) {
            return;
        }

        char body[80];
        trace_format_body(body, sizeof(body), before.pc, before.inst);
        char extra[112];
        {
            const uint32_t rd = (before.inst >> 7) & 0x1f;
            if (rd != 0 && rd < (uint32_t)NR_GPR) {
                snprintf(extra, sizeof(extra), "%s%s; %s<=0x%08x", body,
                         (body[0] != '\0') ? " " : "", rv32_reg_name[rd], cpu.get_gpr((int)rd));
            } else {
                snprintf(extra, sizeof(extra), "%s", body);
            }
        }

        char text[kTraceTextMax];
        snprintf(text, sizeof(text), "I %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
                 stat.cycle_nr, stat.inst_nr, before.pc, before.inst, extra);

        for (size_t k = strlen(text); k > 0 && text[k - 1] == ' '; ) {
            text[--k] = '\0';
        }

        Tracer::Record rec;
        rec.kind = TRACE_I;
        rec.cycle = stat.cycle_nr;
        rec.inst_nr = stat.inst_nr;
        rec.pc = before.pc;
        rec.inst = before.inst;
        rec.len = 4;
        rec.text = text;
        // 历史回显用**截断后**的 logbuf：S4 基线里打的正是它（不是未截断的 line）
        rec.echo = st.logbuf;
        cpu.get_tracer().record(rec);
    }

private:
    Simlator &cpu;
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
