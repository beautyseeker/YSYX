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
