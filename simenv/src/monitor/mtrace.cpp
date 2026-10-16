// =============================================================================
// mtrace.cpp —— M 行（访存）记录（T2，格式见 docs/Trace_guide.md §2.2）
// =============================================================================
#include "monitor.h"
#include "core/Trace.hpp"
#include "Simlator.hpp"

#include <inttypes.h>

#if SIM_MTRACE

namespace {

struct Row {
    uint64_t cycle   = 0;
    uint64_t inst_nr = 0;
    uint32_t pc      = 0;
    uint32_t inst    = 0;
    char     body[60];
};


bool begin(uint32_t kind, uint32_t addr, uint32_t pc, uint32_t inst, Row &row) {
    Simlator *sim = Simlator::try_instance();
    if (sim == nullptr) {
        return false;
    }
    const CPU_Statistic &stat = sim->get_statistic();
    row.cycle   = stat.cycle_nr;
    row.inst_nr = stat.inst_nr + 1;
    row.pc      = pc;
    row.inst    = inst;
    return sim->get_tracer().wanted_mem(kind, row.cycle, row.inst_nr, pc, addr);
}

void emit(uint32_t kind, const Row &row, uint32_t addr, int len, const char *text) {
    Simlator &sim = Simlator::get_instance();
    Tracer::Record r;
    r.kind    = kind;
    r.cycle   = row.cycle;
    r.inst_nr = row.inst_nr;
    r.pc      = row.pc;
    r.inst    = row.inst;
    r.len     = len;
    r.addr    = addr;
    r.text    = text;
    sim.get_tracer().record(r);
}

// LOAD 的字节数由 funct3 推（0/4=lbu 1/5=lhu 2/6=lw → 1/2/4 B）
int load_len(uint32_t inst) {
    const uint32_t funct3 = (inst >> 12) & 0x7u;
    if (funct3 != 3 && funct3 <= 6) {
        return 1 << (funct3 & 3u);
    }
    return 4;   // 未知/非法编码：按字打（列宽与 mask 仍然自洽）
}

}  // namespace

// 一次数据读。npc 的值是 RAM 返回的**整个字**（不是符号扩展后的 load 结果）：按字节/半字
// load 的取值由 RTL 的 LSU 自己切，trace 只如实记总线上的数据 + len/mask。
void mtrace_mem_read(uint32_t addr, uint32_t data, uint32_t pc, uint32_t inst) {
    Row row;
    if (!begin(TRACE_M, addr, pc, inst, row)) {
        return;
    }
    trace_format_body(row.body, sizeof(row.body), pc, inst);
    const int len = load_len(inst);
    const uint32_t mask = ((1u << len) - 1u) << (addr & 3u);
    // `; op=…` 只在"这条读的归属指令看起来不像 load"时出现：T0 实测为 0 次，留着是为了
    // 将来 RTL 时序一变就能在 trace 里立刻看出来（而不是静默记错一条）。
    const bool odd = ((inst & 0x7fu) != 0x03u);
    char note[96];
    if (odd) {
        snprintf(note, sizeof(note), "R M[%08x]->%08x len=%d mask=0x%x ; op=0x%02x",
                 addr, data, len, mask, inst & 0x7fu);
    } else {
        snprintf(note, sizeof(note), "R M[%08x]->%08x len=%d mask=0x%x", addr, data, len, mask);
    }
    // body（反汇编）定宽补齐 + note（Trace_guide.md §2.1）：M 行与 I 行的第 7 列从同一列开始
    char extra[112];
    trace_body_note(extra, sizeof(extra), row.body, note);
    char text[kTraceTextMax];
    snprintf(text, sizeof(text), "M %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
             row.cycle, row.inst_nr, row.pc, row.inst, extra);
    emit(TRACE_M, row, addr, len, text);
}

// 一次数据写。mask 直接用 RTL 给的 wstrb（npc 的 DPI 天然带它），len 由 mask 推出 ——
// 所以"半个字/一个字节"的写在这里不会丢信息。
void mtrace_mem_write(uint32_t addr, uint32_t data, uint32_t wmask, uint32_t pc, uint32_t inst) {
    Row row;
    if (!begin(TRACE_M, addr, pc, inst, row)) {
        return;
    }
    trace_format_body(row.body, sizeof(row.body), pc, inst);
    const uint32_t mask = wmask & 0xfu;
    const int len = __builtin_popcount(mask);
    const bool odd = ((inst & 0x7fu) != 0x23u);
    char note[96];
    if (odd) {
        snprintf(note, sizeof(note), "W M[%08x]<-%08x len=%d mask=0x%x ; op=0x%02x",
                 addr, data, len, mask, inst & 0x7fu);
    } else {
        snprintf(note, sizeof(note), "W M[%08x]<-%08x len=%d mask=0x%x", addr, data, len, mask);
    }
    char extra[112];
    trace_body_note(extra, sizeof(extra), row.body, note);
    char text[kTraceTextMax];
    snprintf(text, sizeof(text), "M %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
             row.cycle, row.inst_nr, row.pc, row.inst, extra);
    emit(TRACE_M, row, addr, len, text);
}

// -----------------------------------------------------------------------------
// host 侧调试访存（mode=DBG）：sdb 的 `x`/`p` 与表达式里的 `*addr` 走 vaddr_read/vaddr_write，
// 也就是这里。它们**不是** DUT 的访存（不经过 DPI），所以必须与 DUT 的记录区分开。
// pc/inst 用宿主快照（调试时 CPU 停在某条指令上，快照就是它）。
// -----------------------------------------------------------------------------
namespace {

void dbg_row(uint32_t addr, uint32_t data, int len, char dir) {
    Simlator *sim = Simlator::try_instance();
    if (sim == nullptr) {
        return;
    }
    Tracer &tr = sim->get_tracer();
    const CPU_Statistic &stat = sim->get_statistic();
    const uint32_t pc = (uint32_t)sim->get_pc(), inst = (uint32_t)sim->get_inst();
    if (!tr.wanted_mem(TRACE_M, stat.cycle_nr, stat.inst_nr, pc, addr)) {
        return;
    }
    char body[60];
    trace_format_body(body, sizeof(body), pc, inst);
    const uint32_t mask = ((1u << len) - 1u) << (addr & 3u);
    char note[96];
    snprintf(note, sizeof(note), "%c M[%08x]%s%08x len=%d mask=0x%x mode=DBG",
             dir, addr, (dir == 'R') ? "->" : "<-", data, len, mask);
    char extra[112];
    trace_body_note(extra, sizeof(extra), body, note);   // body 定宽补齐 + note（Trace_guide.md §2.1）
    char text[kTraceTextMax];
    snprintf(text, sizeof(text), "M %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
             stat.cycle_nr, stat.inst_nr, pc, inst, extra);

    Tracer::Record r;
    r.kind = TRACE_M;
    r.cycle = stat.cycle_nr;
    r.inst_nr = stat.inst_nr;
    r.pc = pc;
    r.inst = inst;
    r.len = len;
    r.addr = addr;
    r.text = text;
    tr.record(r);
}

}  // namespace

void mtrace_dbg_read(uint32_t addr, uint32_t data, int len) {
    dbg_row(addr, data, len, 'R');
}

void mtrace_dbg_write(uint32_t addr, uint32_t data, int len) {
    dbg_row(addr, data, len, 'W');
}

#else

// SIM_MTRACE=0：调用点不必 #if，这里是空函数（与观察者工厂同一个套路）
void mtrace_mem_read(uint32_t, uint32_t, uint32_t, uint32_t) {}
void mtrace_mem_write(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
void mtrace_dbg_read(uint32_t, uint32_t, int) {}
void mtrace_dbg_write(uint32_t, uint32_t, int) {}

#endif  // SIM_MTRACE
