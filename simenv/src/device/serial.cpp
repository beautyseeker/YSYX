#include "dpi_c.h"
#include <sys/time.h>
#include <stdio.h>
#include "Simlator.hpp"
#include "monitor.h"   // T3：dtrace_mmio_write（D 行）
#include "difftest.h"

enum MMIO_ADDR {
    SERIAL_ADDR = 0x10000000
};

uint64_t get_time_internal() {
    struct timeval now;
    gettimeofday(&now, NULL);
    uint64_t us = now.tv_sec * 1000000 + now.tv_usec;
    return us;
}

uint64_t get_uptime() {
    auto *sim = Simlator::try_instance();
    if (sim == nullptr) return 0;
    uint64_t boot_time = sim->get_statistic().boot_time;
    if (boot_time == 0) return 0;
    uint64_t now = get_time_internal();
    return now - boot_time;
}

extern "C" {
    void mmio_write(uint32_t addr, int data, uint32_t wmask) {
        if (addr == SERIAL_ADDR) {
            dtrace_mmio_write(addr, (uint32_t)data, wmask);
            putchar(data & wmask);
            // 写握手发生在这条 store 退休之前；下一次提交让参考模型采纳 DUT 寄存器
            difftest_skip_ref();
        } else {
            Simlator *sim = Simlator::try_instance();
            const uint32_t pc = (sim != nullptr) ? (uint32_t)sim->get_pc() : 0;
            const uint32_t inst = (sim != nullptr) ? (uint32_t)sim->get_inst() : 0;
            trace_event(sim, pc, inst,
                        "MMIO write to unknown address 0x%08x (data=0x%08x mask=0x%08x)",
                        addr, data, wmask);
        }
    }
}
