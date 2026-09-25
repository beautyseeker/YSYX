#include "common.h"

extern word_t paddr_read(paddr_t addr, int len);
extern void pmem_write(paddr_t addr, int len, word_t data);
extern bool in_pmem(paddr_t addr);

word_t vaddr_ifetch(vaddr_t addr, int len) {
    return paddr_read(addr, len);
}

/* sdb / 表达式求值：soc 下 MROM 由 paddr_read 单独处理，不能一律当 pmem */
word_t vaddr_read(vaddr_t addr, int len) {
    return paddr_read(addr, len);
}

void vaddr_write(vaddr_t addr, int len, word_t data) {
    Assert(in_pmem(addr), "vaddr_write: 0x%08x not in pmem", (uint32_t)addr);
    pmem_write(addr, len, data);
}
