#include "common.h"
#include "platform.h"
#include "nvboard.h"
#include <cstdio>
#include <cstring>
#include <algorithm>

// ysyxSoC MROM：0x20000000，大小 4KB；内容由 load_mrom(.bin) 填入，DPI mrom_read 读出
constexpr uint32_t MROM_BASE = 0x20000000;
constexpr size_t   MROM_SIZE = 0x1000;
static uint8_t mrom[MROM_SIZE];

constexpr uint32_t FLASH_BASE = 0x30000000;
constexpr size_t   FLASH_SIZE = 0x10000000;
static uint8_t flash[FLASH_SIZE];

bool in_mrom(paddr_t addr) {
    return addr >= MROM_BASE && addr < MROM_BASE + MROM_SIZE;
}

static long load_file(const char *path, uint8_t *buf, size_t cap, const char *what) {
    FILE *fp = fopen(path, "rb");
    Assert(fp, "Can not open %s image '%s'", what, path);

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    long n = std::min<long>(size, (long)cap);
    Assert(fread(buf, 1, n, fp) == (size_t)n, "fread %s failed", what);
    fclose(fp);
    return n;
}

/** 把 char-test.bin 装入 mrom[]；超出 4KB 截断。path==nullptr 则清零。 */
long load_mrom(const char *path) {
    memset(mrom, 0, sizeof(mrom));
    if (path == nullptr) {
        Log("MROM: no image, filled with zeros");
        return 0;
    }
    long n = load_file(path, mrom, MROM_SIZE, "MROM");
    Log("MROM loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
        path, n, MROM_BASE, MROM_BASE + (uint32_t)n);
    return n;
}

long load_flash(const char *path) {
    memset(flash, 0, sizeof(flash));
    if (path == nullptr) {
        Log("flash: no image, filled with zeros");
        return 0;
    }
    long n = load_file(path, flash, FLASH_SIZE, "flash");
    Log("flash loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
        path, n, FLASH_BASE, FLASH_BASE + (uint32_t)n);
    return n;
}

/* 程序放在 FLASH@0x30000000，由 bootloader 搬运；不写入 guest_to_host(RESET_VECTOR)。需要裸 .bin */
long platform_load_img(const char *path) {
    return load_flash(path);
}

void nvboard_bind_all_pins(TOP_NAME *top);

void platform_init(DutTop *top) {
    nvboard_bind_all_pins(top);
    nvboard_init();
}

void platform_tick() {
    nvboard_update();
}

void platform_reset_pins(DutTop *top) {
    top->externalPins_gpio_in = 0;
    top->externalPins_ps2_clk = 0;
    top->externalPins_ps2_data = 0;
    top->externalPins_uart_rx = 1;
}

extern "C" {
    // flash_read不同于mrom_read,它传入的addr是24位的flash索引，而非真正的总线地址
    void flash_read(int32_t addr, int32_t *data) {
        uint32_t off = ((uint32_t)addr) & ~3u;
        Assert(off + 3 < FLASH_SIZE, "flash_read bad addr 0x%08x", (uint32_t)addr);
        memcpy(data, &flash[off], sizeof(int32_t));
    }

    // 由于memcpy一次复制4字节，传入地址需要按「字对齐地址」返回整个字（小端）。
    void mrom_read(int32_t addr, int32_t *data) {
        uint32_t off = ((uint32_t)addr - MROM_BASE) & ~3u;
        Assert(off + 3 < MROM_SIZE, "mrom_read bad addr 0x%08x", (uint32_t)addr);
        memcpy(data, &mrom[off], sizeof(int32_t));
    }
}
