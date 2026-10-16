// =============================================================================
// dtrace.cpp —— D 行（设备访问）记录（T3，格式见 docs/Trace_guide.md §2.2）
// =============================================================================
#include "monitor.h"
#include "core/DeviceMap.hpp"
#include "core/Trace.hpp"
#include "Simlator.hpp"

#include <inttypes.h>

#if SIM_DTRACE

void dtrace_mmio_write(uint32_t addr, uint32_t data, uint32_t wmask) {
    Simlator *sim = Simlator::try_instance();
    if (sim == nullptr) {
        return;
    }
    Tracer &tr = sim->get_tracer();
    const CPU_Statistic &stat = sim->get_statistic();
    const uint32_t pc   = (uint32_t)sim->get_pc();
    const uint32_t inst = (uint32_t)sim->get_inst();
    const uint64_t inst_nr = stat.inst_nr + 1;   // 与 M 行同口径：事件先于该指令退休

    if (!tr.wanted_mem(TRACE_D, stat.cycle_nr, inst_nr, pc, addr)) {
        return;   // 门控 + 过滤在格式化之前（Trace_guide.md §4）
    }

    const DeviceRegion *dev = device_lookup(addr);
    char dev_txt[48];
    if (dev != nullptr) {
        // `%.15s`：给出上界，gcc 才能证明下面两处 snprintf 装得下（-Wformat-truncation）
        snprintf(dev_txt, sizeof(dev_txt), "Dev#%d %.15s@%08x", device_index(dev), dev->name,
                 dev->base);
    } else {
        dev_txt[0] = '\0';   // 未登记地址：只打裸地址（调用方一般已经先报了 MMIO 错误）
    }

    // UART 的 wmask 是**按字节展开**的 32 位掩码（npc/vsrc/core/UART.sv:14-21：
    // {8{wstrb[3]},8{wstrb[2]},8{wstrb[1]},8{wstrb[0]}}），与 npc_pmem_write 的 4 位 strobe
    // 不同口径 —— 所以这里如实打 32 位值，len 数的是"哪些字节通道被使能"。
    const uint32_t mask = wmask;
    const int len = __builtin_popcount((mask & 0x1u) | ((mask >> 8) & 0x2u) |
                                       ((mask >> 16) & 0x4u) | ((mask >> 24) & 0x8u));

    // 人类可读解码（Trace_guide.md §2.2：只给最常用的设备加，不做通用寄存器解码）
    char byte_txt[16];
    byte_txt[0] = '\0';
    if (dev != nullptr && dev->ascii) {
        const unsigned ch = (data & mask) & 0xffu;   // UART 写口只认低字节（serial.cpp 同口径）
        if (ch >= 0x20u && ch < 0x7fu) {
            snprintf(byte_txt, sizeof(byte_txt), " byte='%c'", (char)ch);
        } else {
            snprintf(byte_txt, sizeof(byte_txt), " byte=0x%02x", ch);
        }
    }

    char note[64];
    snprintf(note, sizeof(note), "W data=0x%08x mask=0x%08x%s ; skip_ref", data, mask, byte_txt);
    char extra[96];
    trace_body_note(extra, sizeof(extra), dev_txt, note);
    char text[kTraceTextMax];
    snprintf(text, sizeof(text), "D %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
             stat.cycle_nr, inst_nr, pc, inst, extra);

    Tracer::Record r;
    r.kind = TRACE_D;
    r.cycle = stat.cycle_nr;
    r.inst_nr = inst_nr;
    r.pc = pc;
    r.inst = inst;
    r.len = len;
    r.addr = addr;
    r.text = text;
    tr.record(r);
}

#else

void dtrace_mmio_write(uint32_t, uint32_t, uint32_t) {}   // make DTRACE=1 才有设备 trace

#endif  // SIM_DTRACE
