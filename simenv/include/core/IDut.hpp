#pragma once
// =============================================================================
// IDut.hpp —— DUT（被测设计）边界契约（S2，见 README §2/§3.1/§6）
// -----------------------------------------------------------------------------
// 目的：让引擎（core/）**看不见** Verilator 顶层类型与平台层次路径。
//
// 现状（S1 结束时）引擎/平台直接摸 DUT 的 4 类地方，本契约逐条接管：
//   a) 采样信号  Simlator.hpp:155-159  DUT_CPU_SIG(top->rootp, PC_current/PC_next/
//                                      instruction/fire) 与 top->reset
//                NPC.cpp:284          DUT_CPU_SIG(top->rootp, gpr)[idx]
//                → IDut::sample() / IDut::sample_regs()
//   b) 时钟/复位 NPC.cpp:123,128       top->clock = 0/1; top->eval()
//                NPC.cpp:256-260      top->reset = 1/0; platform_reset_pins(top)
//                → IDut::tick() / IDut::reset_sequence()
//   c) 生命周期  NPC.cpp:38,45,57      top->final()（$final / 性能报告）
//                NPC.cpp:100-104,125,131  top->trace(tfp,99) + tfp->dump()
//                → IDut::final() / IDut::wave_on() / IDut::wave_off()
//   d) 平台钩子  src/platform/{npc,SoC}.cpp  DPI 回调、复位引脚、每拍 platform_tick()
//                → DutHooks（回调表；S2 已接线：存储见 src/core/dut_hooks.cpp）
//                （S2 后适配器仍在同样两个路径，但文件内容已变成 IDut 的实现，见下）
//
// 与 README §3.1 定稿接口：同名 sample() / reset_sequence() / load_image()，
// CoreSnapshot 字段照抄；有 **3 处偏差（S2 按此落地）**：
//   偏差 1：README 的 tick_platform()（每拍副动作）+ §3.3 的 engine.advance() 合并为
//     tick(n)。理由：推进一拍必须动 clk 引脚，而引擎不能认识引脚名（这正是 S2 的目的）；
//     每拍副动作（nvboard_update / 串口）由适配器在 tick() 内做（偏差 5 据此删掉了 DutHooks::on_cycle）。
//     若坚持保留 tick_platform()，请指明"谁负责翻转 clk"。
//   偏差 2：README §3.1 未列 final()/wave_on()/wave_off()，但引擎今天有 top->final() 与
//     tfp->dump()（NPC.cpp:38,45,57,125,131）。不搬进适配器，引擎仍要 include Verilator
//     类型，S2 的目的达不到 → 单列这 3 个方法。
//   偏差 3：gpr[] **不能**和 pc/inst/fire 同刻采样。RTL 时序：fire/PC_current 是边沿
//     **之前**的提交指示（本拍上升沿才写回 GPR / 更新 PC），gpr 在边沿**上**更新；今天
//     的实现正是"边沿前采 pc/inst，边沿后 update_DUT_state() 读 gpr"：
//       NPC.cpp:166-171（采样 → clock_tick(1)）、NPC.cpp:196-201（difftest 才读 gpr）、
//       NPC.cpp:305-310（update_DUT_state 逐寄存器读）。
//     合成一个每拍 sample() 会让 difftest 比对错一拍（拿上一次结果比 NEMU 本次），
//     所以拆成 sample()（每拍必调，边沿前）+ sample_regs()（仅 difftest/sdb 需要时调）。
//
// S2 已落地：src/platform/{npc,SoC}.cpp 是这两个接口的实现（含各自的 DPI 外壳），Simlator 只经
// IDut* 访问 DUT（引擎头里不再出现 verilated.h / dut_top.h）。装配期的两处进一步收敛，
// 偏离上一版 DutHooks 草案（理由各见其处）：
//   偏差 4：DutHooks 去掉 mem_read/mem_write —— npc 的 RAM 就是 core 的 pmem（同一个
//     guest_to_host()），DPI 直接调普通函数即可；绕钩子表只会给每次访存加一层间接调用，
//     而这两个函数本来也不碰引擎状态。
//   偏差 5：DutHooks 去掉 on_cycle —— 每拍副动作已在 IDut::tick() 内完成（偏差 1 的结论），
//     没有消费者。
//
// 依赖与陷阱：
//   1) 需要 Makefile 注入的 -DPLATFORM_NPC / -DPLATFORM_SOC（决定 simconfig.h:51-63 的
//      地址空间）：平台编译期配置，不是 Verilator 类型；除此之外无需任何 -D。
//      （core 彻底脱离 PLATFORM_* 属于 S4 的 Config 工作，本步不动。）
//   2) 默认实参绑定在**静态类型**上：引擎一律经 IDut&/IDut* 调用，默认值是安全的；
//      反过来，对派生类对象写 `MyDut d; d.reset_sequence();` 会编译失败（override 不带
//      默认值），此时请显式传参或改经 IDut& 调用。
//
// 实现状态：S2 已完成（适配器 + 钩子表接线 + 引擎只依赖本头）；后续阶段的装配计划见 README §6。
// =============================================================================

#include <string>
#include "common.h"  // word_t / vaddr_t

// 通用寄存器个数（RV32E = 16）。README §2 规定 core 不得 include isa 的具体头，故这里立
// core 级常量；ISA 层落地后应加 `static_assert(NR_GPR == kNrGpr)` 把两者钉死（S4）。
constexpr int kNrGpr = 16;

// 复位保持拍数（对应 NPC.cpp:257,260 今天硬编码的 15）
constexpr uint64_t kResetHoldCycles = 15;

// 一次采样的核状态（字段名/类型照 README §3.1）。
// 采样时刻见"偏差 3"：pc/next_pc/inst/fire/in_reset 在时钟上升沿**之前**采，
// gpr[] 由 sample_regs() 在边沿**之后**填。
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

// DUT 抽象：引擎只依赖这个接口（8 个方法，README §3.2 要求 ≤10）。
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

    // ---- 时钟 ----
    // 推进 n 拍：每拍「上升沿 eval →（波形 dump）→ 下降沿 eval →（每拍副动作）」
    // （对应 NPC.cpp:121-135 的 clock_tick）
    virtual void tick(uint64_t n) = 0;

    // ---- 复位时序 ----
    // 拉高 reset → hold 拍 → 驱动 pins → 拉低 reset → hold 拍（对应 NPC.cpp:253-265）
    virtual void reset_sequence(const ResetPins &pins = ResetPins(),
                                uint64_t hold = kResetHoldCycles) = 0;

    // ---- 镜像装载 ----
    // 返回装入字节数（对应平台层的 platform_load_img：npc 装 pmem，SoC 装 flash）
    virtual long load_image(const std::string &path) = 0;

    // ---- 生命周期 ----
    virtual void final() = 0;                    // RTL $final（性能报告；进程内一次）
    virtual void wave_on(const char *path) = 0;  // SIM_WAVE=0 时空实现
    virtual void wave_off() = 0;                 // 冲刷并关闭 VCD（atexit 路径调用）
};

// -----------------------------------------------------------------------------
// DutHooks —— 板级/内存层 → core 的回调表（S2 已接线：存储见 src/core/dut_hooks.cpp）
// -----------------------------------------------------------------------------
// 现状问题：DPI 的 extern "C" 符号是**链接期**按名字绑定的（无法运行时注册），但它们的
// 函数体在直接摸单例：src/memory/pmem.cpp 的 handle_mem_access_error/handle_sys_brk
// 里 `Simlator::instance` → 平台层反向依赖引擎，无法单独测试（README §1 症状 3）。
// S2 做法：extern "C" 外壳保留（链接期需要），函数体改成转投这张表；core 不再被反向依赖。
// 只收「需要引擎状态 / 退出流程」的回调，对应关系：
//   handle_mem_access_error → fatal_trap  （打印 trap + set_state(ABORT) + exit(-1)）
//   handle_sys_brk          → ebreak_exit （打印 trap(state=a0) + set_state(END)）
// 不进表的两类（偏差 4/5）：npc_pmem_read/write 直连 core 的 guest_to_host()；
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
// 由 src/platform/<平台>.cpp 实现（文件名 = $(PLATFORM)，Makefile 只编当前平台那一份）。argc/argv 转给适配器，
// 由它交给 Verilated::commandArgs()（+plusargs 归 RTL 消费）；main 因此不需要认识
// Verilator 与顶层类型。
IDut *dut_create(int argc, char **argv);
