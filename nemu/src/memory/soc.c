// Functional ysyxSoC memory/device model for generating PC traces, not timing.
#include <memory/soc.h>
#ifndef CONFIG_TARGET_AM
#include <memory/host.h>

bool nemu_soc_mode = false;
typedef struct {
  paddr_t base;
  size_t size;
  bool readonly;
  uint8_t *data;
} SocMemory;

static SocMemory regions[] = {
  {0x0f000000, 0x2000, false, NULL},     // SRAM, loader + stack
  {0x20000000, 0x1000, true, NULL},      // MROM
  {0x30000000, 0x10000000, true, NULL},  // flash, raw .bin load address
  {0x80000000, 0x400000, false, NULL},   // PSRAM
  {0xa0000000, 0x8000000, false, NULL},  // SDRAM
};
static uint8_t uart[8], gpio[16];
static uint64_t timer_latch;
extern uint64_t g_nr_guest_inst;

static SocMemory *region_at(paddr_t addr, size_t len) {
  for (size_t i = 0; i < ARRLEN(regions); ++i) {
    SocMemory *r = &regions[i];
    if (addr >= r->base && (uint64_t)addr - r->base < r->size &&
        len <= r->size - ((uint64_t)addr - r->base)) return r;
  }
  return NULL;
}

void soc_init(void) {
  for (size_t i = 0; i < ARRLEN(regions); ++i) {
    regions[i].data = calloc(1, regions[i].size);
    Assert(regions[i].data, "cannot allocate SoC memory");
  }
  Log("ysyxSoC functional mode: flash reset at 0x30000000; UART always ready; timer counts instructions");
}

uint8_t *soc_guest_to_host(paddr_t addr, size_t len) {
  SocMemory *r = region_at(addr, len);
  Assert(r, "SoC memory range out of bounds: " FMT_PADDR " length=%zu", addr, len);
  return r->data + (addr - r->base);
}

word_t soc_read(paddr_t addr, int len) {
  Assert(len == 1 || len == 2 || len == 4, "unsupported SoC read length %d", len);
  SocMemory *r = region_at(addr, len);
  if (r) return host_read(r->data + (addr - r->base), len);
  if (addr >= 0x10000000 && (uint64_t)addr + len <= 0x10000008) {
    uart[5] = 0x60;  // THRE/TEMT: no cycle-accurate UART polling delay
    uart[2] = 1;     // no pending interrupt
    return host_read(uart + addr - 0x10000000, len);
  }
  if (addr >= 0x10002000 && (uint64_t)addr + len <= 0x10002010)
    return host_read(gpio + addr - 0x10002000, len);
  if ((addr == 0x02000000 || addr == 0x02000004) && len == 4) {
    // AM reads high then low. Also accept standalone/repeated low reads.
    if (addr == 0x02000004) timer_latch = g_nr_guest_inst;
    else if (!timer_latch) timer_latch = g_nr_guest_inst;
    word_t value = addr == 0x02000004 ? timer_latch >> 32 : (uint32_t)timer_latch;
    if (addr == 0x02000000) timer_latch = 0;
    return value;
  }
  panic("unsupported SoC read at " FMT_PADDR " length=%d", addr, len);
}

void soc_write(paddr_t addr, int len, word_t data) {
  Assert(len == 1 || len == 2 || len == 4, "unsupported SoC write length %d", len);
  SocMemory *r = region_at(addr, len);
  if (r) {
    Assert(!r->readonly, "write to SoC ROM at " FMT_PADDR, addr);
    host_write(r->data + (addr - r->base), len, data);
    return;
  }
  if (addr >= 0x10000000 && (uint64_t)addr + len <= 0x10000008) {
    if (addr == 0x10000000 && !(uart[3] & 0x80)) putchar(data & 0xff);
    host_write(uart + addr - 0x10000000, len, data);
    return;
  }
  if (addr >= 0x10002000 && (uint64_t)addr + len <= 0x10002010) {
    host_write(gpio + addr - 0x10002000, len, data);
    return;
  }
  panic("unsupported SoC write at " FMT_PADDR " length=%d", addr, len);
}
#endif
