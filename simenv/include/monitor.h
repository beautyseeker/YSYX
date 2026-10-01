#pragma once
#include "npc.h"
#include "Simlator.hpp"
#include "isa.h"

void print_statistic(Simlator* cpu);
void print_trap_state(Simlator* cpu, int state);
// 看门狗超时：打印诊断信息后以非 0 退出码结束仿真（reason 说明是哪一级阈值触发）
void print_watchdog_state(Simlator* cpu, const char* reason);


uint64_t get_uptime();
uint64_t get_time_internal();

void mtrace_mem_read(uint32_t addr, uint32_t data, uint32_t pc, uint32_t inst);
void mtrace_mem_write(uint32_t addr, uint32_t data, uint32_t wmask, uint32_t pc, uint32_t inst);

// mode=DBG：调试器/表达式求值触发的宿主访存（sdb 的 x/p 与 `*addr`），与 DUT 真实访存
// 分开（§3.2：否则调试器自己的读会把 trace 污染得一塌糊涂）
void mtrace_dbg_read(uint32_t addr, uint32_t data, int len);
void mtrace_dbg_write(uint32_t addr, uint32_t data, int len);

// D 行（设备访问）：npc 的 mmio_write（UART）是目前唯一宿主可见的设备访问口；
// SoC 的外设都在 RTL 内、宿主看不见 → 待 T5 的 tap。
void dtrace_mmio_write(uint32_t addr, uint32_t data, uint32_t wmask);

