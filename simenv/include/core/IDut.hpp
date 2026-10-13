#pragma once
// =============================================================================
// IDut.hpp —— DUT（被测设计）边界契约（S2，见 README §2/§3.1/§6）
// -----------------------------------------------------------------------------
// 目的：让引擎（core/）**看不见** Verilator 顶层类型与平台层次路径。
// =============================================================================

#include <cstdint>
#include <memory>
#include <string>
#include "common.h"  // word_t / vaddr_t

constexpr int kNrGpr = 16;

// 复位保持拍数（对应 NPC.cpp:257,260 今天硬编码的 15）
constexpr uint64_t kResetHoldCycles = 15;

struct CoreSnapshot {
    vaddr_t  pc       = 0;      // RTL: PC_current  —— 今天 get_pc()
    vaddr_t  next_pc  = 0;      // RTL: PC_next     —— 今天 get_pc_next()
    uint32_t inst     = 0;      // RTL: instruction —— 今天 get_inst()
    bool     fire     = false;  // RTL: fire，提交沿之前为高 —— 今天 get_fire()
    bool     in_reset = false;  // 引擎驱动的 reset 引脚电平 —— 今天 in_reset()
    word_t   gpr[kNrGpr] = {};  // 寄存器堆：边沿后由 sample_regs() 填
};

// 复位期间给顶层输入引脚赋的确定值。只有 SoC 顶层有这些引脚（今天硬编码在
// src/platform/SoC.cpp:76-81 的 platform_reset_pins 里）；npc 适配器忽略。
struct ResetPins {
    uint8_t gpio_in  = 0;
    uint8_t ps2_clk  = 0;
    uint8_t ps2_data = 0;
    uint8_t uart_rx  = 1;  // 空闲态为高
};

// DUT 抽象：引擎只依赖这个接口
// 一份二进制只跑一个 (ISA, 平台) 组合，运行期多态买不到收益；虚接口的价值在契约清晰，
// 所以只放"事实来源"（DUT 信号 / 镜像 / 时钟推进），不放"流程"（execute/看门狗/统计留在 core）。
class IDut {
public:
    virtual ~IDut() = default;

    // ---- 采样（只读，不推进时钟）----
    // 每拍必调一次（时钟上升沿之前）：pc / next_pc / inst / fire / in_reset
    virtual void sample(CoreSnapshot &s) = 0;
    // 边沿之后调（仅 difftest / sdb 需要时）：填 s.gpr[]
    virtual void sample_regs(CoreSnapshot &s) = 0;

    // ---- 平台时钟步进更新 ----
    virtual void tick(uint64_t n) = 0;

    // ---- 复位时序 ----
    // 拉高 reset → hold 拍 → 驱动 pins → 拉低 reset → hold 拍（对应 NPC.cpp:253-265）
    virtual void reset_sequence(const ResetPins &pins = ResetPins(),
                                uint64_t hold = kResetHoldCycles) = 0;

    // ---- 镜像装载 ----
    // 返回装入字节数（对应平台层的 platform_load_img：npc 装 pmem，SoC 装 flash）
    virtual long load_image(const std::string &path) = 0;

    // ---- 性能计数器（采集）----
    virtual size_t perf_count() const = 0;              // = perf_flat 元素个数
    virtual void   read_perf(uint64_t *out) const = 0;  // out 至少 perf_count() 个

    // ---- 生命周期 ----
    virtual void final() = 0;                    // RTL $final（性能报告；进程内一次）
    virtual void wave_on(const char *path, uint64_t slice_cycles, int keep) = 0;
    virtual void wave_off() = 0;                 // 冲刷并关闭 VCD（atexit 路径调用）
};

// -----------------------------------------------------------------------------
// DutHooks —— 板级/内存层 → core 的回调表（S2 已接线：存储见 src/core/dut_hooks.cpp）
// -----------------------------------------------------------------------------
// mrom_read/flash_read（SoC 外设存储）留在板级实现；每拍副动作在 IDut::tick() 内。
struct DutHooks {
    void *ctx = nullptr;  // 由 core 提供，回调时原样回传（core 内部状态句柄）

    // 访存映射失败：RTL 的 LSU 报出「访问地址 addr，映射地址 mapped_addr」
    void (*fatal_trap)(void *ctx, paddr_t addr, paddr_t mapped_addr) = nullptr;
    // ebreak：退出码由 core 自己从 DUT 读（a0 = x10），故不带参数
    void (*ebreak_exit)(void *ctx) = nullptr;
};

// 钩子表的安装/读取（core 侧实现：src/core/dut_hooks.cpp）
void dut_hooks_install(const DutHooks &hooks);
// 未安装时各函数指针为 nullptr，调用前必须判空
const DutHooks &dut_hooks();

// -----------------------------------------------------------------------------
// 装配入口：平台适配器工厂
// -----------------------------------------------------------------------------
std::unique_ptr<IDut> dut_create(int argc, char **argv);
