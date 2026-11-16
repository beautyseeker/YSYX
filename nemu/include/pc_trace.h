#ifndef __PC_TRACE_H__
#define __PC_TRACE_H__
#include <common.h>
#ifndef CONFIG_TARGET_AM
void init_pc_trace(const char *path);
void pc_trace_write(vaddr_t pc);
void pc_trace_flush(void);
#else
static inline void pc_trace_write(vaddr_t pc) { (void)pc; }
static inline void pc_trace_flush(void) {}
#endif
#endif
