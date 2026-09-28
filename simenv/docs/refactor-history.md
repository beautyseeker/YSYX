# simenv 重构档案：设计草案 + 逐阶段验收证据（归档）

> **这是历史档案，不是入门文档。**
> 上手请看 [`../README.md`](../README.md)；理解设计与接口请看 [`../DESIGN.md`](../DESIGN.md)。
>
> 本文原样保留重构期间逐阶段写下的「合同 + 取证 + 验收」记录，价值在于**每一处改动都留着当时的理由和证据**：
> 症状表、编译期宏的依赖取证、每阶段的双平台逐字节对拍结果、以及踩过的坑。
>
> 阅读顺序建议：**§1 症状**（当初为什么要重构）→ **§6 阶段记录**（每步做了什么、验收判据是什么、顺手修了哪些预存在 bug）；
> §2–§4 与 §5 是当时的接口/宏解耦草案与定稿（**现状以 `../DESIGN.md` 为准**）；§7 是当年定下的"不做"清单；§8 是回归脚本的用法与对拍细节。
>
> 原名 `simenv/README.md`（提交 `bd9eb52d` 时它还是主 README）｜分支 `sim`（自 `main@7b529ca3` 切出）｜进度：**S0–S4 已完成**，下一步 **S5 看门狗「复位自愈 + 程序喂狗」**。
> **修订 v1（2026-09-27）**：新增需求「与 NEMU 的 Kconfig 宏彻底解耦」→ 新 §5，并把它排为 **S1**；原 S1（DUT 边界）起的阶段顺延为 S2–S5。

## 1. 为什么要重构（现状症状）

`npc/sim/miniRV/` 一个目录里塞了 4 类职责，且互相双向依赖：

| 现有文件 | 实际承担 | 应归属 |
|---|---|---|
| `src/NPC.cpp` | 引擎循环 `execute/clock_tick/reset`、看门狗、ISA 寄存器名表、配置解析 | core + isa |
| `include/Simlator.hpp` | 引擎头 + 平台信号访问（`DUT_CPU_SIG(top->rootp, ...)`）+ 配置/统计结构 | core + dut |
| `src/platform/{npc,SoC}.cpp` | DPI 钩子、内存模型、镜像装载、复位引脚 | platform/{npc,SoC}.cpp（S2 后：IDut 适配器，路径不变） |
| `src/memory/*`、`src/device/*` | 访存/串口，且直接反调 `Simlator::instance` | dut 提供、core 消费 |
| `src/monitor/*` | sdb、difftest、反汇编、trap/看门狗打印 | debug + isa |

具体症状（都是耦合的直接后果）：

1. **引擎看得见平台信号**：`include/Simlator.hpp:150-153` 直接写死 `DUT_CPU_SIG(top->rootp, PC_current)` 等层次化路径；换平台/ISA 要改引擎头文件。
2. **主循环堆特性 IFDEF**：`src/NPC.cpp` 的 `execute()` 里 difftest、watchpoint、看门狗各插一段 → 每加一个功能都要改引擎。
3. **平台层反调引擎单例**：`src/memory/pmem.cpp:83-96` 的 DPI 回调里直接 `Simlator::instance->set_state(...)`、`exit(-1)` → 平台与引擎双向依赖，无法单独测试。
4. **C 风格配置解析**：`include/Simlator.hpp:70-82` 用 `char*`+`strncmp`+`atoi/strtoull`，**未知参数静默忽略**（`KEY=value` 曾被误判为镜像路径正是这个设计放大的）。（**S4 已消除**：`core/Config.hpp` 单点解析，认不出来直接报错退出）
5. **所有权模糊**：`statistic/config/dut_data/npc_state` 裸指针 `new/delete`，而所有 `exit()` 路径都不走析构。（**S4 已消除**：值成员 + `unique_ptr`，`InstTracer` 归 ITRACE 观察者）
6. **复位/统计语义不清**：`reset()` 会把统计整体清零、无条件把状态设成 RUNNING（详见看门狗重构的讨论记录）。
7. **编译期配置寄生在 NEMU 的 Kconfig 上**：`include/common.h:10` 直接 `#include <autoconf.h>`，而这个头是 `nemu/.config` 经 `make menuconfig` 生成的 `nemu/include/generated/autoconf.h` —— 于是 simenv 的**类型**（`word_t`）、**地址空间**（`PMEM_BASE`/`RESET_VECTOR`）、**寄存器个数**（`NR_GPR`）、**功能开关**（`ITRACE`/`DIFFTEST`/`WATCHPOINT`…）全都跟着 **NEMU 的配置**走；当前 `npc/build/` 下已有 **65 个** `.d` 依赖文件把 NEMU 的 autoconf.h 列为编译依赖。详见 **§5**（本次新增需求）。

## 2. 目标分层

```
simenv/
├── README.md                 # 本文
├── main.cpp                  # 装配 + 入口：唯一知道"选哪个 ISA/平台"的地方
├── include/                  # 对外接口头
│   └── core/                 #   Config.hpp / IDut.hpp / IIsa.hpp / Simulator.hpp / Observer.hpp
├── src/
│   ├── core/                 # 引擎：execute/clock_tick/reset/看门狗/统计/波形/退出  ← 无 ISA/平台代码
│   ├── isa/riscv/            # 寄存器名表、RV32E/RV64、反汇编、ITRACE
│   ├── platform/npc.cpp      # Verilator top=TopMiniRV：信号快照、DPI 钩子、RAM/UART、复位引脚、镜像
│   ├── platform/SoC.cpp      # Verilator top=ysyxSoCFull：MROM/FLASH XIP、nvboard、复位引脚、镜像
│   └── debug/                # sdb / difftest / watchpoint（feature 层 = 观察者实现）
└── build/                    # 共享 make 片段（`npc/Makefile` include 它）
```

> S2 后的现状与上面的差距（逐步收敛）：引擎实现暂时还在 `src/NPC.cpp`，只把钩子表拆到
> `src/core/dut_hooks.cpp`；适配器平铺在 `src/platform/`，**文件名就是** Makefile 的
> `$(PLATFORM)`，即 `npc.cpp` 与 `SoC.cpp`（**SoC 是大写**；两个平台共用一个目录，
> `npc/Makefile:201-204` 按 `$(PLATFORM)` 二选一编译）；旧 `include/platform.h` 已随 S2 删除。
> S4 后新增/调整：`include/core/Config.hpp` + `src/core/config.cpp`（命令行解析的唯一入口）、
> `include/monitor/itrace.hpp`（`InstTracer` 类型 + ITRACE 私有状态，归观察者所有）；
> `CPU_Config` 已改名 `Config` 并从 `Simlator.hpp` 搬走。

依赖方向**单向**：`main → core → (IIsa, IDut)`；`dut/* → core 的钩子接口`；`debug/* → core`。
**core 不允许 include 任何 dut/isa 的具体头文件。**

## 3. 接口设计

### 3.1 每拍快照（唯一每拍都要调的接口）

```cpp
struct CoreSnapshot {
    vaddr_t  pc = 0, next_pc = 0;
    uint32_t inst = 0;
    bool     fire = false;      // 本拍有指令被接收（单发射顺序核里 ≈ 提交）
    bool     in_reset = false;
    word_t   gpr[kNrGpr] = {};  // 由 ISA 决定 NrGpr（RV32E = 16）
};

class IDut {
public:
    virtual ~IDut() = default;
    virtual void sample(CoreSnapshot &s) = 0;          // 层次化信号路径只允许出现在这里
    virtual void sample_regs(CoreSnapshot &s) = 0;     // 寄存器堆：只在 difftest / sdb 需要时采
    virtual void tick(uint64_t n) = 0;                 // 推进 n 拍：clk 翻转 + 每拍副动作 + 波形 dump
    virtual void reset_sequence(const ResetPins &pins = ResetPins(),
                                uint64_t hold = kResetHoldCycles) = 0;
    virtual long load_image(const std::string &path) = 0;
    virtual void final() = 0;                          // RTL $final（性能报告）
    virtual void wave_on(const char *path) = 0;        // SIM_WAVE=0 时空实现
    virtual void wave_off() = 0;
};
```

**S2 定稿（2026-09-27 落地，8 个方法）**：与上面草案有 3 处差异，逐条理由写在
`include/core/IDut.hpp` 的头注释里：

1. `tick_platform()` 并入 `tick(n)` —— 推进一拍必须动 `clk` 引脚，而引擎不该认识引脚名（这正是
   S2 的目的）；每拍副动作由适配器在 `tick()` 内自己做（SoC 的 `nvboard_update()`）。
2. 补 `final()/wave_on()/wave_off()` —— 否则引擎仍要 include Verilator 类型（`top->final()`、
   `tfp->dump()`），S2 的目的达不到。
3. `gpr[]` 与 pc/inst/fire 拆开采：RTL 里 `fire/PC_current` 是时钟沿**之前**的提交指示，GPR 在
   沿**上**写回 —— 同刻采样会让 difftest 错一拍，所以拆成 `sample()` + `sample_regs()`。

另：`DutHooks`（板级/内存层 → core 的回调表，DPI 外壳只转投，见 `src/core/dut_hooks.cpp`）与
`dut_create()`（平台适配器工厂，见 `src/platform/<平台>.cpp`）落地在同一个头里；实现期把钩子表
从 5 个回调收敛到 2 个（`fatal_trap` / `ebreak_exit`），理由见 `IDut.hpp` 的"偏差 4/5"。

### 3.2 为什么不是"所有方法都虚"（对 Idea 1 的修正）

- `execute/clock_tick/看门狗/统计/退出/difftest 编排` 是**引擎策略**，所有平台共用**同一份实现**。把它们做成虚函数，等于"每加一个平台就复制一遍主循环"，恰好是这次要消除的重复。**虚的边界应该是"事实来源"（DUT 信号、ISA 名字表），不是"流程"。**
- `get_filename/parse` 与 ISA/平台**无关** → 属于 `Config`（值语义类），不该进接口。
- 把 `virtual get_pc()/get_gpr(i)/get_inst()/get_fire()` 换成**每拍一次 `sample()`**：虚调用从"每拍 N 次"降到 1 次，且 ITRACE / difftest / watchpoint / sdb / 看门狗**共用同一份快照**（单一事实来源，不再出现"这里读提交前、那里读提交后"的口径漂移）。
  - S2 实现补充：`execute()` 每拍采**两次** —— 沿**前**一次取提交信息（`fire/pc/inst`），沿**后**一次取新 PC（看门狗打印、`npc_state`）；寄存器堆只在 difftest / sdb 需要时用 `sample_regs()` 刷新（理由见 §3.1 定稿第 3 条）。
- 一份二进制只跑一个 `(ISA, 平台)` 组合（由 `-DPLATFORM_*`/`TOP_NAME` 决定），运行期多态买不到收益；虚接口的价值在**契约清晰**，所以**接口必须小**（≤10 个方法）。将来若要零开销可换 CRTP/模板——只要接口小，两者可互换。
- `NPC_State`（pc / state / halt_ret）**不是平台专属**，它是**核状态**：留在 core，可改名 `CoreState`；真正必须赶出 core 的是层次化信号路径与 `platform_reset_pins` 这类东西。

### 3.3 观察者：把 IFDEF 从 `execute()` 里清出去（比接口更值钱）

```cpp
class CommitObserver {
public:
    virtual ~CommitObserver() = default;
    virtual void on_commit(const CoreSnapshot &s) = 0;
};
```

difftest / watchpoint / ITRACE / 性能统计 / 看门狗 / 性能报告都实现它，`execute()` 只剩：

```
for (each cycle) { dut->sample(snap); engine.advance();   // clock_tick + cycle_nr
                   for (obs : observers) obs->on_commit(snap); }
```

- **S3 实现补充（定稿与草案的 3 处差异，每处都有具体消费者）**：落地成 `core/Observer.hpp` 的 `CommitObserver` 三钩子——
  1. `on_cycle(before, after)`（**每拍**）：看门狗必须每拍都看，因为"连续 N 拍没有指令退休"恰恰发生在没有提交的拍上，只挂 `on_commit` 会在卡死时彻底失声；
  2. `on_reset()`：观察者的私有状态（看门狗的"连续无退休拍数"）随仿真复位归零（S3 前是 `Simlator::reset()` 里显式清零），S5 的"看门狗复位自愈"也复用这个钩子；
  3. `on_cycle` 同时给**沿前/沿后**两份快照（沿前取提交信息 `pc/inst/fire/in_reset`，沿后取本拍结束时的新 PC），与 §3.1 的"偏差 3"同一口径，观察者不必去摸引擎成员。
  调用时刻 = 每拍 `clock_tick(1) + 计数器自增 → 沿后采样 → on_cycle → （若本拍退休）on_commit`；**顺序即注册顺序**（`src/core/observers.cpp`：看门狗 → difftest → 监视点 → ITRACE），其中"监视点在 ITRACE **之前**"是有意保留的——监视点打印的 `npc_state->logbuf` 是**上一条**退休指令的 ITRACE 记录，调换顺序会改变输出。
- **S4 补两个钩子（偏差 4/5）**：`on_init()` 让功能做自己的运行期资源初始化（ITRACE 加载 capstone），`on_report()` 让功能把自己的诊断信息追加进异常/看门狗报告（ITRACE 打指令环）。动机是 S3 之后 monitor.cpp 里还剩两处直呼具体功能（`Simlator::instance->itracer->init_disasm()` 与 `print_watchdog_state()` 里的 `#if SIM_ITRACE`），S4 用引擎的两个转发（`init_observers()` / `report_diagnostics()`）替掉，**位置与 S4 前逐字节一致**（`init_disasm()` 会打印 capstone 路径，所以调用点仍留在 `init_monitor` 而不是 `Simlator::init`）。

## 4. 目录命名

**推荐 `simenv/`**（simulation environment）：与仓库里 `abstract-machine`/`nvboard`/`ysyxSoC` 的命名密度一致，语义无歧义。

备选与否决理由：

| 候选 | 评价 |
|---|---|
| `sim/` | 太泛（含不含 RTL、测试？），且与已有 `npc/sim/` 概念撞车 |
| `simcore/` | 目录里还要放平台适配代码，叫 core 名不符实 |
| `vsim/`、`dutsim/` | 晦涩，看不出是"仿真环境" |
| `emu/` | 在 ysyx 语境里 `emu` 指 NEMU 那种 ISA 模拟器，会误导 |

改名成本是一次 `git mv`，随时可改。

## 5. 新增需求：与 NEMU 的 Kconfig 宏彻底解耦（= S1）

> 背景：`common.h` 里一行 `#include <autoconf.h>`，让 NPC/SoC 仿真器的编译期配置寄生在 **NEMU 的 menuconfig** 上。这是当年"先跑起来再说"留下的账，本次一并清掉。

### 5.1 现状取证（2026-09-27，以当前 `nemu/.config` 为准）

**(a) 真的在生效的寄生依赖**（值确实来自 NEMU 的 `autoconf.h`）：

| NEMU 宏（当前值） | simenv 引用点 | 后果 |
|---|---|---|
| `CONFIG_MBASE`(0x80000000) | `src/memory/pmem.cpp:11`、`include/common.h:44-45` | NPC 的 pmem 基址 = **NEMU 的 DRAM 基址** |
| `CONFIG_MSIZE`(0x8000000) | `src/memory/pmem.cpp:12`、`include/common.h:45,172` | pmem 大小、`PMEM64` 判定 |
| `CONFIG_PC_RESET_OFFSET`(0x0) | `include/common.h:46` | **NPC 的复位向量** = MBASE + 这个偏移 |
| `CONFIG_RVE`(y) | `include/isa.h:5`(`NR_GPR`)、`src/NPC.cpp:72-84`(`rv32_reg_name[]`) | 寄存器个数 16/32、`DUT_data.gpr[]` 长度、difftest 逐寄存器比对上限 |
| `CONFIG_RT_CHECK`(y) | `src/memory/pmem.cpp:46,64` | 非法 `len` 是 assert 还是静默返回 |
| `CONFIG_ISA_riscv`(y) | `src/utils/disasm.cpp:58-66` | Capstone 架构选择 |
| `CONFIG_TRACE`(y) | `src/monitor/monitor.cpp:18-21` | 打印 NEMU 语义的"会生成 trace 日志文件"提示（simenv 根本没有该日志） |
| `CONFIG_DEVICE`(y) | 仅注释（`monitor.cpp:151`、`sdb.cpp:278`） | 无 |

**(b) "幽灵开关"**——名字抄的是 NEMU 的 Kconfig 选项，但当前 `nemu/.config` 里**根本不存在**这些项，于是 `IFDEF()`/`MUXDEF()` 静默变空、功能**恒关闭**：
`CONFIG_ITRACE`、`CONFIG_MTRACE`、`CONFIG_DTRACE`、`CONFIG_FTRACE`、`CONFIG_DIFFTEST`、`CONFIG_WATCHPOINT`、`CONFIG_EXPR_TEST`、`CONFIG_ISA64`、`CONFIG_TARGET_AM`。

- **后果 1（现状即坏）**：simenv 里的 **ITRACE / difftest / watchpoint 全是死代码**——`src/cpu/dut.cpp:37` 的 `#ifdef CONFIG_DIFFTEST` 让整个 difftest 实现退化成 `init_difftest(){}` 空壳；`src/NPC.cpp:188-205` 三块提交后处理全被裁掉；`include/Simlator.hpp:132` 的 `itracer` 成员压根不存在。
- **后果 2（定时炸弹）**：NEMU 的 Kconfig 里 `ITRACE`、`WATCHPOINT` 都是 `default y`。只要在 `nemu/` 下跑一次 `make menuconfig` 并直接保存，`.config` 会被重新计算并写入这两项 → **NPC 仿真器的编译结果当场改变**（多出从未编译过的 `cpu->itracer` 分支，很可能直接编不过）。

**(c) 铁证**：`npc/build/*/obj/*/*.d` 中有 **65 个**目标文件把 `nemu/include/generated/autoconf.h` 列为依赖；这条线就是 `npc/Makefile:109` 的 `INC_PATH += $(NEMU_HOME)/include/generated`。NEMU 一重配，NPC 全体重编、行为跟着 nemu 走。

**(d) 顺带发现的死宏**：`include/npc.h:8` 的 `DEFAULT_SIM_CYCLES = SIM_CYCLES`（`SIM_CYCLES` 只在 `npc/sim/digital/*` 那套板级仿真里定义，当前构建未定义）与 `npc.h:9` 的 `RING_BUFFER_SIZE`，二者都无人使用 → 本次一并删除。

### 5.2 目标状态（做完的判据）

1. **simenv 对 `nemu/` 零依赖**：删除 `common.h` 的 `#include <autoconf.h>`；`npc/Makefile` 删除 `INC_PATH += $(NEMU_HOME)/include/generated`（**保留** `-include $(NPC_ROOT)/../Makefile`，那是 tracer/`git_commit` 用的，与配置无关）。判据见 §5.3 T1。
2. **开关必须显式定义（0 或 1），代码用 `#if SIM_XXX`**，不再用"未定义即关闭"的 `IFDEF()` 魔法——幽灵宏再也不可能静默失效；同时打开 `-Wundef` 兜底。
3. **三类宏各归其位**：

| 类别 | 现名（NEMU 血统） | 新名 / 新归属 |
|---|---|---|
| 功能开关 | `CONFIG_WAVE`、`CONFIG_PERF`（本就是自己的，只是名字像 NEMU 的） | `SIM_WAVE`、`SIM_PERF`（`npc/Makefile` 注入） |
| 功能开关 | `CONFIG_ITRACE`/`MTRACE`/`DTRACE`/`FTRACE`/`DIFFTEST`/`WATCHPOINT`/`EXPR_TEST` | `SIM_ITRACE`/`SIM_MTRACE`/`SIM_DTRACE`/`SIM_FTRACE`/`SIM_DIFFTEST`/`SIM_WATCHPOINT`/`SIM_EXPR_TEST`，由 `make ITRACE=1 …` 注入，**默认 0**（默认值写在 `simconfig.h`） |
| 功能开关 | `CONFIG_RT_CHECK` | `SIM_RT_CHECK`，默认 1 |
| 平台/ISA 参数 | `CONFIG_MBASE`/`MSIZE`/`PC_RESET_OFFSET`/`RVE`/`ISA64` | `SIM_MBASE`/`SIM_MSIZE`/`SIM_PC_RESET_OFFSET`/`SIM_RVE`/`SIM_ISA64`，由新增的 `include/simconfig.h` 按 `PLATFORM_NPC`/`PLATFORM_SOC` 提供 → **NPC 的地址空间由 NPC 自己定** |
| 工具宏（非 CONFIG） | `MUXDEF`/`IFDEF`/`Assert`/`Trace`/`str()`/`ANSI_*`… | 保留在 `common.h`，但删掉 `Assert` 里的 `CONFIG_TARGET_AM` 分支（仿真器永远是 host 进程，只剩 `fprintf(stderr)` 一条路） |

4. **开关要能真的用起来**：`ITRACE=1 / MTRACE=1 / DTRACE=1 / FTRACE=1 / DIFFTEST=1 / WATCHPOINT=1 / RT_CHECK=0` 每个都单独能编过并跑通冒烟（现在给了参数也**毫无效果**）。注意 `BUILD_VARIANT` 要把这些开关算进 build 目录名，否则切换开关会误用旧 `.o`（现有 `TRACE`/`PERF` 已这么做，扩成通用的 `$(FEATURE_VARIANT)`）。
5. **语义纠正**：`monitor.cpp:18-21` 那段 `CONFIG_TRACE` 提示是 NEMU 的语义（"会生成 trace 日志文件"），simenv 里没有该日志 → 改成 `SIM_ITRACE` 的真实含义（"打印指令环"）或删除。
6. **`simconfig.h` 是开关的唯一真相源**：新同学打开这一个文件就能看到仿真器有哪些编译期开关、默认值是什么；`npc/Makefile` 只负责把 `make XXX=1` 翻译成 `-DSIM_XXX=1`。

### 5.3 验收测试（已并入 `simenv/tests/run_smoke.sh`）

- **T1 解耦（黄金判据）✅ 已验证**：`--no-nemu-config` — 临时 `mv nemu/include/generated/autoconf.h`，`trap` 保证还原；用独立 `BUILD_DIR`（`npc/build/npc-t1`、`SoC-t1`）从零编译 + 跑冒烟。
  - 2026-09-27 结果：**双平台全新编译通过 + 11 用例全 PASS + T2 PASS**，退出后 autoconf.h 已自动还原。
  - 独立目录是为了不复用旧 `.o`，否则测不出"编译期依赖"是否真的断了。
- **T2 免疫 ✅ 已验证**：simenv 代码里 grep 不到被当宏使用的 `CONFIG_*`（只剩两处注释在讲"以前是 NEMU 的什么"，脚本会忽略注释行）。
- **T3 开关可用 ✅ 已验证**：`ITRACE=1` 能编出 `npc/build/npc-itrace/`（目录名带 `-itrace`，不会串用旧 `.o`）并打印 `[cycle=…]` 指令 trace；`RT_CHECK=0` 编出 `npc/build/npc-nort/`。
- **T4 编译期兜底 ✅ 已生效**：`CXXFLAGS_COMMON` 加了 `-Wundef`，本次双平台全新编译 **0 warning**。
- **T5（运行时依赖，暂不修）**：`ITRACE` 的 capstone 走 `dlopen($NEMU_HOME/tools/capstone/repo/libcapstone.so.5)`（`src/utils/disasm.cpp:37-45`）——这是**运行期**取 NEMU 仓库里的 .so，不是 Kconfig 耦合，本次保留；将来可加 `SIM_CAPSTONE_LIB` 覆盖或退回系统 `-lcapstone`。

- **T6 构建新鲜度 ✅ 已生效**：`--build`（含 `--no-nemu-config`）构建完成后，校验二进制确实比**它自己的编译前提**新（输入集刻意照 `npc/Makefile:215` 的 `VSRCS + SIM_MAIN + SIM_SRCS + SIM_HDRS` 抄：`simenv/{src,include,sim_main.cpp}`、`npc/vsrc`、`npc/include`，SoC 再加 `ysyxSoC/{perip,build}` 并按 `:93` 排除 5 个 NPC 本地 RTL；**不含** README/测试脚本，免得"改了文档没重编"假失败），两个平台还要排除**对方**的适配器文件 `simenv/src/platform/{npc,SoC}.cpp`（`npc/Makefile:201-204` 按 `$(PLATFORM)` 二选一编译，改了另一个平台的文件而没重编本二进制是正常的），否则判 FAIL——专治"make 静默不重建、冒烟跑的还是旧二进制"。踩过一次：`FEATURE_VARIANT` 用反斜杠续行（`\`+换行 在 make 的变量赋值里等于**一个空格**）→ `BUILD_DIR` 带空格 → make 认不出目标；现在 `npc/Makefile` 对 `BUILD_DIR` 有解析期防呆（空/含空格直接 `$(error)`），冒烟脚本再用 mtime 兜第二道。

## 6. 迁移阶段（每阶段必须"双平台跑通"才进下一阶段）

- **S0 ✅ 已完成** 纯搬家：`npc/sim/miniRV/{include,src,sim_main.cpp}` → `simenv/`，只改 `npc/Makefile` 的 `SIM_DIR`/`INC_PATH`，**零逻辑改动**，可随时回退。（双平台冒烟 11/11 通过）
- **S1 ✅ 已完成（宏解耦，见 §5；提交见 git log）**：丢掉 `autoconf.h`，`CONFIG_*` → 自己的 `SIM_*`，开关显式定义 0/1，`-Wundef` 兜底。排在 DUT 边界之前的理由：它的产物就是后面各阶段要用的**词汇表**（`SIM_MBASE`/`NR_GPR`/`SIM_ITRACE`/`word_t` 的来源），先定词汇，S2 的接口就不用二次改名；且它风险低、可机械验证（T1）。
- **S2 ✅ 已完成（DUT 边界）**：`core/IDut.hpp` 契约落地（`sample/sample_regs/tick/reset_sequence/load_image/final/wave_on/wave_off`，3 处定稿差异见 §3.1）；`src/platform/{npc,SoC}.cpp` 接管层次化信号路径、时钟/复位/波形、镜像装载与各自 DPI 外壳；`Simlator`/`Simlator.hpp` 里 `DUT_CPU_SIG`、`verilated.h`、`dut_top.h`、`top->*` 全部消失（只留 `IDut*` + 每拍快照）；DPI 钩子改成注册到 `src/core/dut_hooks.cpp` 的钩子表，`src/memory/pmem.cpp` 不再反向依赖 `Simlator::instance`（症状 3 消除）；旧 `src/platform/{npc,SoC}.cpp`（含 `platform_init`/`platform_tick` 的那份）与 `include/platform.h` 已删除，新适配器改为 `src/platform/{npc,SoC}.cpp`（路径同名，内容换成 `IDut` 实现）。验收：双平台重编 0 warning、冒烟 13/13、且 12 个用例的 inst/cycles/CPI 与 S2 前逐字节一致。
- **S3 ✅ 已完成（观察者化）**：`core/Observer.hpp` 定下三钩子（见 §3.3 实现补充），difftest / 监视点 / ITRACE / 看门狗各迁成 `src/cpu/dut.cpp`、`src/monitor/sdb/watchpoint.cpp`、`src/monitor/itrace.cpp`、`src/monitor/watchdog.cpp` 里的一个观察者（工厂在自己文件里按 `#if SIM_XXX` 返回对象或 `nullptr`）；`src/core/observers.cpp` 是全工程唯一的装配点；`src/NPC.cpp` 的 `execute()` 瘦成 `step()` 三步（采样 → 推进时钟 → 通知观察者），引擎自身零功能开关。同时把 `InstTracer::push_irring/print_irring` 从引擎文件搬进 ITRACE 观察者（对象所有权仍留在引擎，属 S4）。验收：① 双平台 12 用例（cpu-tests × 2 平台）与前 S3 树**逐字节一致**；② 变体构建（`ITRACE=1 WATCHPOINT=1`）下 ITRACE 输出、监视点触发打印（读的正是 ITRACE 写的 `npc_state->logbuf`）、看门狗报告（含 IRING dump）三条路径也**逐字节一致**；③ `STALL=<n>` / `CYCLES=<n>` 两条看门狗路径运行期各自命中（退出码 255），默认阈值不误报；④ 冒烟 `PASS=14 FAIL=0`。
  - **顺手修的预存在 bug**：`CPU_Config::parse()` 里看门狗阈值原写作 `strncmp(argv[i], "DOG=", 6)`——拿 6 字节去比一个 4 字节字面量（`"DOG="` 之后紧跟 `'\0'`），于是任何 `DOG=<数字>` 都会在第 5 字节（数字 vs `'\0'`）不等，stall 阈值**永远设不上**（`npc/Makefile` 里 `DOG=` 的转发也因此形同虚设）；取值偏移 `+6` 本身就说明前缀本该是 6 字符。现按用户可见提示（`monitor.cpp` 的 `STALL=<cycles>`）与成员注释统一成 `STALL=`，长度/偏移自洽，`npc/Makefile` 同步改名（`STALL=N`）。
- **S4 ✅ 已完成（风格与接口清理）**：① `Config` 类（原 `CPU_Config`）搬进 `core/Config.hpp` + `src/core/config.cpp`，成为**命令行解析的唯一入口**（S4 前引擎与 monitor 各解析一份、口径不同）：镜像路径相对/绝对都收（S4 前只认 `/home*`，相对路径被静默丢弃 → 日志里 `program <name>` 少一个名字）、`std::filesystem::path::filename()` 取代 `strrchr`、选项存 `std::optional<std::string>`（保持 `Parsed arguments` 行里"未给出 = `(null)`"的打印口径）、**未知参数/非法数值一律 usage + 非 0 退出**（S4 前静默按默认值跑）；② 所有权：`statistic/config/dut_data/npc_state` 从裸 `new/delete` 改成值成员（`npc_state` 顺带从"未初始化内存"变成零初始化），`IDut` 由 `dut_create()` 交 `unique_ptr` 给引擎，`InstTracer` 连同指令环一起归 ITRACE 观察者私有；③ 单例收敛：`Simlator::instance` 私有化为 `s_instance`，外部只经 `get_instance()`（断言非空）/`try_instance()`（可空），`Simlator` 禁止拷贝；④ 虚接口定型：`Observer` 补 `on_init()`/`on_report()` 两个钩子（monitor 不再直呼 ITRACE）、`IDut::dut_create` 返回 `unique_ptr`、`kNrGpr == NR_GPR` 用 `static_assert` 钉死。验收：① 双平台重编 **0 warning / 0 error**（另：`DIFFTEST=1` 与 `TRACE=1` 两个变体构建也各编过一次，均 0 warning）；② 双平台 12 例与 S3 树**逐用例逐字节一致**（12 个 `.log` 经归一化后 `same=12 diff=0`）；③ 新行为的专测——未知参数 `FOO=1`、非法数值 `CYCLES=abc`、两个镜像各自报错并以退出码 1 结束，`--help` 列出全部引擎开关，`STALL=5`/`CYCLES=100` 命中看门狗（退出码 255）而 `STALL=1000000` 不误报，相对路径镜像 + `--batch` 在后（AM `make run` 的顺序）能打印真文件名且 inst/cycles/CPI 与基线一致；④ 冒烟 `PASS=14 FAIL=0`；⑤ 变体 `ITRACE=1 WATCHPOINT=1` 下 S3 二进制与 S4 二进制 **A/B 逐字节**（除 argv[0] 路径/堆地址/行号/编译时间这些本来就该变的）：`itrace.log` 1431 行、`wd.log` 130 行（含 16 行 IRING dump，正是新的 `on_report()` 路径）、`wp.log` 76 行（1 次监视点打印，读的正是 ITRACE 写的 `logbuf`），capstone 加载行在同为第 12 行 → `on_init` 的位置没变。
  - **顺手修的预存在 bug（同族）**：`VCD=<file>` 卡在"配置解析晚于使用"——S4 前波形在**构造函数**里按环境变量 `VCD_FILE` 打开，而命令行 `VCD=` 到 `init()` 才解析，于是 `VCD=` 永远不生效（与 S3 修的 `DOG=` 同一个坑：开关存在但没人真的拨过）。现在 `Config::parse` 先取 `VCD_FILE` 作缺省、`VCD=` 覆盖它，`wave_on()` 挪到解析之后调用。
- **S5 需求落地（原 S4）**：看门狗"复位自愈 + 程序喂狗"在新架构上实现（替代在旧代码上打补丁）。
- 阶段顺序不可调换的理由：S2 的 `CoreSnapshot` 要引用 S1 定下的类型与常量；S3 的 observer 挂在 S2 的每拍快照上；S5 的看门狗复位要复用 S2 的 `reset_sequence`。
- 构建入口：**S0~S4 期间 `npc/Makefile` 仍是唯一入口**（AM 的 `abstract-machine/scripts/platform/{npc,SoC}.mk` 的 `run:` 会调 `$(MAKE) -C $(NPC_HOME) ... sim`）。S4 已结束，入口是否搬到 `simenv/Makefile` 留到 S5 开工前单独决定（一次只改一件事）。
- `npc/sim/digital/*`（板级示例，当前 Makefile 未引用）本轮不动，确认归属后再搬。

## 7. 明确"不做"的事

- DPI 回调必须保持 `extern "C"`（Verilator DPI 是 C ABI）：`npc_pmem_read/write`、`mmio_write`、`handle_sys_brk`、`handle_mem_access_error`、`mrom_read`、`flash_read`。
- `atexit`/`signal(SIGINT)` 保持 C 风格；signal handler 内只做 async-signal-safe 操作。
- 不把 `printf` 家庭风格全换 iostream：要保住 ANSI 配色与 `PERF_FILE` 的文件重定向行为（`src/NPC.cpp:41-55`）。
- 不动 `npc/vsrc`（RTL）与 `abstract-machine/`（除 S5 的明确需求）。
- **不给 simenv 再造一套配置系统**（Kconfig/CMake/menuconfig 一律不做）：开关就是 `simconfig.h` 里的默认值 + `npc/Makefile` 的 `make XXX=1` 覆盖，简单、可 grep、可 diff。
- 不追求"参数化到能同时支持 RV64"：当前只有 RV32E/RV32 两个 `(ISA, 平台)` 组合，`SIM_ISA64` 这类宏保留只为表达清楚，不为将来可能的扩展提前抽象。

## 8. 回归验证（每阶段都跑）

```bash
# npc 平台
make -C npc ARCH=riscv32e-npc build/npc/sim_TopMiniRV
VCD_FILE=/tmp/x.vcd PERF_FILE=/tmp/x.perf ./npc/build/npc/sim_TopMiniRV \
    --batch /abs/path/to/xxx-riscv32e-npc.bin

# SoC 平台
make -C npc ARCH=riscv32e-SoC build/SoC/sim_ysyxSoCFull
./npc/build/SoC/sim_ysyxSoCFull --batch /abs/path/to/xxx-riscv32e-SoC.bin
```

> 注意：`make ... sim` 会触发 ysyx 的 tracer 自动提交（`.git_commit` → 切到 `tracer-ysyx` 分支 `git add -A` 提交再切回当前分支）。重构期间为避免把半成品刷进 tracer，用上面的 `$(SIM_BIN)` 直接目标 + 手工执行。

**已固化**：`simenv/tests/run_smoke.sh`（npc 6 例 + SoC 5 例，共 11 例；另加 T2 宏残留检查、T7 的 S3 验收（引擎里不许再出现每拍功能入口 / `SIM_DIFFTEST`·`SIM_WATCHPOINT`，且 `src/core/observers.cpp` 四个工厂齐全），以及 `--build` / `--no-nemu-config` 时的 T6 构建新鲜度检查，所以汇总显示 `PASS=14`）
- **跑冒烟的节奏（S4 约定）**：**只在阶段收尾跑一次完整回归**（`--build` + 12 例对拍 + 变体专测）。阶段内的实现/清理/重构小步改动，编译过就继续往下写；每改一点就跑一遍回归只会拖慢节奏、搅乱状态，还会掩盖真正的问题。定位 bug 时用最小复现（单条用例直接跑二进制），别为了看一个现象跑整套冒烟。例外只有"用户明确要求"或"某迁移点风险高到必须当场验证"——那就一次性把那组验证做完。
- **阶段验收用的「逐用例对拍」（S2 首次使用，建议后续阶段沿用）**：重构前后各跑同一组镜像，把 stdout **归一化后再 diff**。归一化只允许去掉「本来就该变」的部分：ANSI 颜色码、`Log` 宏的 `[文件:行号 函数]` 前缀、堆地址、`Build time`、perf 输出路径；**其余必须逐字节一致**。S2 用此法确认 12 个用例（npc/SoC × dummy/sum/fib/crc32/mersenne/prime）的 trap 判定与 RTL 性能报告（cycles / inst / CPI）与重构前完全一致——比"冒烟 PASS"强得多的等价性证据。S3 沿用同一组 12 用例（另加变体构建下的 ITRACE / 监视点 / 看门狗三条路径）。**对拍的坑（S3 踩全了，照抄结论即可）**：① 镜像路径写成相对还是绝对会被回显进日志（`Monitor parse Argument` / `img_file` / `program <name> exec`），两次运行必须用同一种写法，否则假 DIFF（S4 起相对路径也能取到文件名，但路径**字符串本身**仍会回显，所以基线用绝对路径的就得继续用绝对路径）；② 前 S3 基线树放在 `git worktree` 里（如 `/tmp/s3/wt-base`）时，源码树根路径会出现在 `Log` 前缀与 Verilator 的 `$finish` 行里，需要额外把该根路径替换回主树路径；③ 测试脚本里 `bash norm.sh` 要显式写 `bash`（脚本没有可执行位时 `./norm.sh` 会静默失败 → **两个空文件相比也是 IDENTICAL**，假绿）；④ **归一化的前缀正则要能匹配上**：S3 用的 `\[[A-Za-z_0-9.\/]+:[0-9]+ [^]]*\] ` 里字符类没有 `-`，而本仓库路径是 `…/ysyx-workbench/…` → 这条正则**从来没生效**，S3 没暴露只是因为那次没动 `monitor.cpp` 的行号；S4 一删 `parse_args`，行号全变，12 例一起报 DIFF（看着像功能不一致，其实只是 `Log` 前缀）。现在改成行首形状 `^\[[^]]*:[0-9]+ [^]]*\] `；并且**归一化结果为空要直接判 FAIL**（第 ③ 条的假绿就是这么来的）。


```bash
./simenv/tests/run_smoke.sh                 # 只跑，要求二进制已存在
./simenv/tests/run_smoke.sh --build         # 先双平台重编再跑（改 Makefile/切分支后必跑）
SMOKE_SLOW=1 ./simenv/tests/run_smoke.sh    # 追加 SoC 的 amtest（含 video，很慢，约 15 min）
```

- 用例：`dummy/sum/fib/crc32/mersenne/prime`（npc）+ `dummy/sum/fib/mersenne/prime`（SoC），判据是出现 `HIT A GOOD TRAP!`。
- **已知的搬家前遗留问题**：`crc32` 在 SoC 上 `HIT A BAD TRAP`（用搬家前的 `npc/build/soc/sim_ysyxSoCFull` 复现，inst/cycles 完全一致），与本目录重构无关，暂不入 SoC 冒烟集，另案排查。
- §5.3 的 T1/T2/T3/T4 宏解耦专项验收（计划以 `--no-nemu-config` 参数并入本脚本）。
- **编译依赖的坑（S1 已修）**：`$(SIM_BIN)` 原先只依赖 `.cpp/.sv`，**改 `simenv/include/*.h` 会被 `make` 判成"已是最新"**，于是跑到旧二进制、得到假通过（S1 期间真踩到一次）。现在 `npc/Makefile` 把 `simenv/include/**/*.h(pp)` 也放进依赖；万一还是不放心，`rm -rf $(OBJ_DIR)`（或删掉 `$(SIM_BIN)`）再编一次。**对拍行为时务必确认二进制是刚编出来的。** **删掉或改名 `simenv/` 的头文件时**（S2 删 `platform.h` 踩到一次）：旧 obj 目录里的 `.d` 仍指向老路径，verilator 的子 make 会报「没有规则可制作目标 …/platform.h，由 NPC.o 需求」并整体失败，此时按上一条 `rm -rf $(OBJ_DIR)` 再编即可。


