#include "common.h"
#include "monitor.h"   // T2：mtrace_dbg_read/write（mode=DBG 的 M 行）

extern word_t paddr_read(paddr_t addr, int len);
extern void pmem_write(paddr_t addr, int len, word_t data);
extern bool in_pmem(paddr_t addr);

word_t vaddr_ifetch(vaddr_t addr, int len) {
    return paddr_read(addr, len);
}

/* sdb / 表达式求值：soc 下 MROM 由 paddr_read 单独处理，不能一律当 pmem */
word_t vaddr_read(vaddr_t addr, int len) {
    word_t data = paddr_read(addr, len);
    // T2：宿主调试读（sdb 的 x/p、表达式里的 `*addr`）进 M 行，但标 mode=DBG ——
    // 它不是 DUT 的访存（不经过 DPI），不标出来会把 trace 污染得看不出真正在跑什么
    mtrace_dbg_read((uint32_t)addr, (uint32_t)data, len);
    return data;
}

void vaddr_write(vaddr_t addr, int len, word_t data) {
    Assert(in_pmem(addr), "vaddr_write: 0x%08x not in pmem", (uint32_t)addr);
    mtrace_dbg_write((uint32_t)addr, (uint32_t)data, len);
    pmem_write(addr, len, data);
}
