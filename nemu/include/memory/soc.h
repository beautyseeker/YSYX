#ifndef __MEMORY_SOC_H__
#define __MEMORY_SOC_H__
#include <common.h>

#ifndef CONFIG_TARGET_AM
extern bool nemu_soc_mode;
void soc_init(void);
uint8_t *soc_guest_to_host(paddr_t addr, size_t len);
word_t soc_read(paddr_t addr, int len);
void soc_write(paddr_t addr, int len, word_t data);
#else
#define nemu_soc_mode false
#endif
#endif
