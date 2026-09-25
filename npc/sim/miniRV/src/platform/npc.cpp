#include "common.h"
#include "platform.h"
#include <cstdio>

extern bool in_pmem(paddr_t addr);
extern uint8_t* guest_to_host(paddr_t paddr);

/* 程序直接装入 pmem@RESET_VECTOR，RTL 的 RAM 与 sdb / DiffTest 共用同一份存储 */
long platform_load_img(const char *path) {
    FILE *fp = fopen(path, "rb");
    Assert(fp, "Can not open image '%s'", path);

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    Assert(in_pmem(RESET_VECTOR) && in_pmem(RESET_VECTOR + size - 1),
           "image '%s' (%ld bytes) does not fit in pmem", path, size);
    Assert(fread(guest_to_host(RESET_VECTOR), 1, size, fp) == (size_t)size, "fread image failed");
    fclose(fp);

    Log("image loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
        path, size, (uint32_t)RESET_VECTOR, (uint32_t)(RESET_VECTOR + size));
    return size;
}

void platform_init(DutTop *top) { (void)top; }

void platform_tick() {}

void platform_reset_pins(DutTop *top) { (void)top; }

extern "C" {
    int npc_pmem_read(int raddr) {
        uint32_t addr = (uint32_t)raddr & ~3u;
        return *(int32_t *)guest_to_host(addr);
    }

    void npc_pmem_write(int waddr, int wdata, char wmask) {
        uint8_t *p = guest_to_host((uint32_t)waddr & ~3u);
        for (int i = 0; i < 4; i++) {
            if ((wmask >> i) & 1) p[i] = (uint8_t)((uint32_t)wdata >> (8 * i));
        }
    }
}
