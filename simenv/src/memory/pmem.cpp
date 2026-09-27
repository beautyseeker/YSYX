#include "common.h"
#include "npc.h"            // SIMERROR 等日志宏
#include "core/IDut.hpp"    // DutHooks / dut_hooks()：DPI 外壳只转投，不再摸引擎单例
#include <cstdio>
#include <cstring>

static uint8_t* pmem = nullptr;

// npc: RAM 的存储本体（RTL 经 DPI npc_pmem_* 访问）
// soc: 0x80000000 处的主机侧镜像，仅供 sdb / DiffTest 使用
constexpr uint32_t PMEM_BASE = SIM_MBASE;
constexpr size_t   PMEM_SIZE = SIM_MSIZE;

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
#if SIM_ISA64
            case 8: return *(uint64_t *)(pmem + addr - PMEM_BASE);
#endif
#if SIM_RT_CHECK
            default: assert(0);
#else
            default: return 0;
#endif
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
#if SIM_ISA64
        case 8: *(uint64_t *)(pmem + addr - PMEM_BASE) = data; return;
#endif
#if SIM_RT_CHECK
        default: assert(0);
#endif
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
#if SIM_MTRACE
    Log("Memory Trace: %s", ANSI_FMT("ON", ANSI_FG_GREEN));
#else
    Log("Memory Trace: %s", ANSI_FMT("OFF", ANSI_FG_RED));
#endif
}

// -----------------------------------------------------------------------------
// DPI 外壳（C ABI，链接期按名字绑定）：RTL 的访存异常 / ebreak 入口。
// 函数体只做**转投**：策略（打印 trap 状态、置仿真状态、退出）由 core 装在 DutHooks 里
// （src/NPC.cpp 的 hook_fatal_trap / hook_ebreak_exit）。本文件因此不再反向依赖
// Simlator 单例（README §1 症状 3）。
// -----------------------------------------------------------------------------
extern "C" {
    void handle_mem_access_error(uint32_t addr, uint32_t mapped_addr) {
        const DutHooks &h = dut_hooks();
        if (h.fatal_trap == nullptr) {
            // 装配顺序出错（钩子该在第一次 eval 之前装好）：宁可当场报错，不要静默继续
            SIMERROR("handle_mem_access_error: core hooks not installed (addr=0x%08x, mapped=0x%08x)",
                     addr, mapped_addr);
            exit(-1);
        }
        h.fatal_trap(h.ctx, addr, mapped_addr);
    }

    void handle_sys_brk() {
        const DutHooks &h = dut_hooks();
        if (h.ebreak_exit == nullptr) {
            SIMERROR("handle_sys_brk: core hooks not installed");
            return;
        }
        h.ebreak_exit(h.ctx);
    }
}
