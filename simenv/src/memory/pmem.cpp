#include "common.h"
#include "monitor.h"
#include "Simlator.hpp"
#include <cstdio>
#include <cstring>

static uint8_t* pmem = nullptr;

// npc: RAM 的存储本体（RTL 经 DPI npc_pmem_* 访问）
// soc: 0x80000000 处的主机侧镜像，仅供 sdb / DiffTest 使用
constexpr uint32_t PMEM_BASE = CONFIG_MBASE;
constexpr size_t   PMEM_SIZE = CONFIG_MSIZE;

bool in_pmem(paddr_t addr) {
    return addr >= PMEM_BASE && addr - PMEM_BASE < PMEM_SIZE;
}

#ifdef PLATFORM_SOC
extern bool in_mrom(paddr_t addr);
extern "C" void mrom_read(int32_t addr, int32_t *data);
#endif

uint8_t* guest_to_host(paddr_t paddr) {
    Assert(in_pmem(paddr), "guest_to_host: addr 0x%08x not in pmem", (uint32_t)paddr);
    return pmem + (paddr - PMEM_BASE);
}
paddr_t host_to_guest(uint8_t *haddr) { return haddr - pmem + PMEM_BASE; }

/** 按 guest 物理地址读；供 sdb `x` 与 DiffTest 使用（非 RTL 总线） */
word_t paddr_read(paddr_t addr, int len) {
#ifdef PLATFORM_SOC
    if (in_mrom(addr)) {
        Assert((addr & 3u) == 0 && len == 4,
               "MROM host read must be word-aligned, addr=0x%08x len=%d", (uint32_t)addr, len);
        int32_t data;
        mrom_read((int32_t)addr, &data);
        return (word_t)data;
    }
#endif
    if (in_pmem(addr)) {
        switch (len) {
            case 1: return *(uint8_t  *)(pmem + addr - PMEM_BASE);
            case 2: return *(uint16_t *)(pmem + addr - PMEM_BASE);
            case 4: return *(uint32_t *)(pmem + addr - PMEM_BASE);
            IFDEF(CONFIG_ISA64, case 8: return *(uint64_t *)(pmem + addr - PMEM_BASE));
            default: MUXDEF(CONFIG_RT_CHECK, assert(0), return 0);
        }
    }
    Assert(0, "paddr_read: unmapped addr 0x%08x", (uint32_t)addr);
    return 0;
}

word_t pmem_read(paddr_t addr, int len) {
    return paddr_read(addr, len);
}

void pmem_write(paddr_t addr, int len, word_t data) {
    Assert(in_pmem(addr), "pmem_write: addr 0x%08x not in pmem", (uint32_t)addr);
    switch (len) {
        case 1: *(uint8_t  *)(pmem + addr - PMEM_BASE) = data; return;
        case 2: *(uint16_t *)(pmem + addr - PMEM_BASE) = data; return;
        case 4: *(uint32_t *)(pmem + addr - PMEM_BASE) = data; return;
        IFDEF(CONFIG_ISA64, case 8: *(uint64_t *)(pmem + addr - PMEM_BASE) = data; return);
        IFDEF(CONFIG_RT_CHECK, default: assert(0));
    }
}

void init_mem() {
    if (pmem == nullptr) {
        pmem = (uint8_t*)malloc(PMEM_SIZE);
        Assert(pmem, "Cannot allocate host pmem, size = %zu", PMEM_SIZE);
        memset(pmem, 0, PMEM_SIZE);
    }
    Log("pmem [" FMT_PADDR ", " FMT_PADDR "]",
        (paddr_t)PMEM_BASE, (paddr_t)(PMEM_BASE + PMEM_SIZE - 1));
    Log("pmem host ptr = %p (malloc %zu)", pmem, PMEM_SIZE);
    Log("Memory Trace: %s", MUXDEF(CONFIG_MTRACE, ANSI_FMT("ON", ANSI_FG_GREEN), ANSI_FMT("OFF", ANSI_FG_RED)));
}

extern void print_trap_state(Simlator* cpu, int state);

extern "C" {
    void handle_mem_access_error(uint32_t addr, uint32_t mapped_addr) {
        auto cpu = Simlator::instance;
        print_trap_state(cpu, -1);
        SIMERROR("%s Memory access error at address: 0x%08x, mapped address: 0x%08x\n",
                cpu->get_img_name(), addr, mapped_addr);
        cpu->set_state(SimState::ABORT);
        exit(-1);
    }

    void handle_sys_brk() {
        auto cpu = Simlator::instance;
        print_trap_state(cpu, cpu->get_gpr(10));
        cpu->set_state(SimState::END);
    }
}
