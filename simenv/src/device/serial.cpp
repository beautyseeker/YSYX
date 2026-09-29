#include "npc.h"
#include <sys/time.h>
#include <stdio.h>
#include "Simlator.hpp"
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
            IOLOG("CPP MMIO Write to SERIAL address: 0x%08x, data: 0x%08x, wmask: 0x%02x\n",
                addr, data, wmask);
            putchar(data & wmask);
            // 写握手发生在这条 store 退休之前；下一次提交让参考模型采纳 DUT 寄存器
            difftest_skip_ref();
        } else {
            SIMERROR("CPP MMIO Write to unknown address: 0x%08x\n", addr);
        }
    }
}
