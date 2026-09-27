#pragma once
#include "common.h"
#include <string>
#include <cstring>
#include <cstdlib>
// 注意（S2 起）：本头不再 include dut_top.h —— 只有 dut 适配器与 sim_main 需要认识
// Verilator 顶层类型；这里放的是 DPI 声明与日志宏，引擎/调试/内存层都用得上。

// 编译期开关统一在 simconfig.h（显式 0/1），不再从 NEMU 的 autoconf.h 取
#define SIM_INFO 1
#define ALWAYS_RUN 0

#if SIM_INFO
#define SIMLOG(format, ...) \
    printf(ANSI_FG_BLUE format ANSI_NONE"\n",##__VA_ARGS__)
#define SIMERROR(format, ...) \
    printf(ANSI_FG_RED format ANSI_NONE "\n",##__VA_ARGS__)
#else
#define SIMLOG(format, ...) ((void)0)
#define SIMERROR(format, ...) ((void)0)
#endif

// trace 宏：关掉时展开成 `((void)0)`（不留副作用，也不依赖"未定义即关闭"的 IFDEF）
#if SIM_DTRACE
#define IOLOG(format, ...) \
    printf(ANSI_FG_BLUE "[%s:%d %s] " ANSI_NONE format "\n", \
         __FILE__, __LINE__, __func__, ##__VA_ARGS__)
#else
#define IOLOG(format, ...) ((void)0)
#endif

#if SIM_MTRACE
#define MEMLOG(format, ...) \
    printf(ANSI_FG_CYAN "[%s:%d %s] " ANSI_NONE format "\n", \
         __FILE__, __LINE__, __func__, ##__VA_ARGS__)
#else
#define MEMLOG(format, ...) ((void)0)
#endif

#if SIM_ITRACE
#define INSTLOG(format, ...) \
    printf(ANSI_FG_GREEN "[%s:%d %s] " ANSI_NONE format "\n", \
         __FILE__, __LINE__, __func__, ##__VA_ARGS__)
#else
#define INSTLOG(format, ...) ((void)0)
#endif


extern "C" void handle_sys_brk();
// 参数名按 RTL 语义（npc/vsrc/miniRV/LSU.sv: import ... (addr, mapped_addr)）；调用方是 core 侧钩子
extern "C" void handle_mem_access_error(uint32_t addr, uint32_t mapped_addr);
extern "C" const char* get_img_path();
extern "C" void mmio_write(uint32_t io_addr, int data, uint32_t wmask);
extern "C" uint64_t mmio_read(uint32_t io_addr);
