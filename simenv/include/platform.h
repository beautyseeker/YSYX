#pragma once

#include "dut_top.h"

// 由 src/platform/$(PLATFORM).cpp 实现，Makefile 只编译其中一个
void platform_init(DutTop *top);        // 仿真器初始化（soc: NVBoard）
void platform_tick();                   // 每个时钟周期调用一次
void platform_reset_pins(DutTop *top);  // 复位期间给顶层输入引脚赋确定值
long platform_load_img(const char *path);
