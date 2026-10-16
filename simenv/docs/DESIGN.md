# simenv 设计与接口说明书

> **面向读者**：第一次接手这套仿真环境的人（以及两个月后忘了细节的自己）。
> 读完本文应能回答三个问题：**① 这套代码为什么长成这样；② 每拍（每个时钟周期）到底发生了什么；③ 要加功能 / 加平台 / 加开关，该动哪个文件。**
>
> 配套文档：[`README.md`](README.md)（怎么编、怎么跑、开关怎么拨）、[`docs/refactor-history.md`](docs/refactor-history.md)（重构当年的症状取证与逐阶段验收证据）。
> 本文描述的是**当前代码的现状（S4 完成态）**；文中提到的"S3 前 / S4 前"是重构前的行为，只为解释"为什么现在这样写"。

## 目录与三分钟速览

- [1. 设计意图](#1-设计意图)：七个症状 → 四条不变量（I1–I4）→ 被否决的方案
- [2. 架构总览](#2-架构总览)：分层图、一次运行的时间线、**每拍时序**
- [3. 接口契约](#3-接口契约)：`IDut` / `CoreSnapshot` / `CommitObserver` / `Config` / `Simlator` / `DutHooks` / `simconfig.h`
- [4. 源码速查表](#4-源码速查表)：每个文件干什么、坑在哪（★ = 先读）
- [5. 扩展指南](#5-扩展指南改哪里)：加功能 / 加平台 / 加参数 / 加 DPI / 加 sdb 命令 / 禁忌
- [6. 关键机制与易踩的坑](#6-关键机制与易踩的坑)：两段采样、观察者顺序、退出路径、复位、看门狗、波形、内存面孔、构建
- [7. 术语表](#7-术语表)

**三分钟版**：`main` 装配「DUT 适配器（`IDut`）」与「引擎（`Simlator`）」，引擎每拍做三件事
**`sample()`（采快照）→ `tick()`（推时钟）→ `notify`（通知观察者）**；difftest / 监视点 / ITRACE / 看门狗都是观察者，
由 `src/core/observers.cpp` 装配；镜像、配置、调试器（sdb）都在外围。引擎不知道任何平台类型，也不知道任何功能开关。

---

## 1. 设计意图

### 1.1 重构前的症状（七个，都是耦合的直接后果）

| # | 症状 | 根因 |
|---|---|---|
| 1 | 引擎看得见平台信号：`Simlator.hpp` 里写死 `DUT_TOP_SIG(top->rootp, PC_current)` 这类 Verilator 层次化路径 | 没有 DUT 边界 |
| 2 | 主循环堆特性 `#if`：`execute()` 里 difftest / 监视点 / ITRACE 各插一段，加功能就得改主循环 | 功能与引擎策略混在一起 |
| 3 | 平台层反调引擎单例：`memory/pmem.cpp` 的 DPI 回调里直接 `Simlator::instance->set_state(...)`、`exit(-1)` | 平台 → 引擎的双向依赖 |
| 4 | C 风格配置解析：`char*` + `strncmp` + `atoi`，**未知参数静默忽略**，且引擎与 monitor 各解析一份、口径不同 | 没有单一配置入口 |
| 5 | 所有权模糊：`statistic/config/dut_data/npc_state` 裸 `new/delete`，而所有 `exit()` 路径都不走析构 | 手工内存管理 + 非常规退出 |
| 6 | 复位/统计语义不清：`reset()` 整体清统计、无条件置 `RUNNING` | 流程散落 |
| 7 | 编译期配置寄生在 NEMU 的 Kconfig 上：`common.h` 直接 `#include <autoconf.h>`，于是 simenv 的**类型宽度、地址空间、寄存器个数、功能开关**都跟着 `nemu/.config` 走 | 历史遗留（详见档案 §5 的取证） |

### 1.2 四条不变量（现在的规矩）

> "不变量"= 后续任何改动都不该破坏的约束。每条都给了**可执行的判据**，改完自己 grep 一遍。

**I1 · 引擎不认识平台，也不认识具体功能。**
引擎（`src/Simulator.cpp`、`include/Simlator.hpp`）只经 `IDut` 访问被测设计；Verilator 类型、层次化信号路径只允许出现在 `src/platform/*`。
判据（`grep -vE '//|\*/'` = 忽略注释行；下面四条命令**当前实测为空**）：

```bash
# ① Verilator 类型 / 层次化路径：只允许在平台适配器里出现
grep -rn 'verilated\.h\|DUT_TOP_SIG' simenv/src simenv/include | grep -vE '//|\*/' \
  | grep -v 'simenv/src/platform\|simenv/include/dut_top.h'        # 应为空
# ② 引擎里的编译期功能开关：只允许 SIM_WAVE / SIM_PERF（生命周期）
#    与 SIM_RVE（寄存器名表，ISA 参数）
grep -rn '#if SIM_' simenv/src/Simulator.cpp simenv/include/Simlator.hpp | grep -vE '//|\*/' \
  | grep -v 'SIM_WAVE\|SIM_PERF\|SIM_RVE'                          # 应为空
```

**I2 · 每拍只有一个事实来源（快照）。**
每拍由引擎采两份 `CoreSnapshot`（沿前 = 提交信息，沿后 = 新的 PC），所有观察者与调试设施读同一份，不再各自去摸 DUT（S2 前 ITRACE / difftest / sdb / 看门狗各有各的读法，口径会漂移）。

**I3 · 功能 = 观察者，引擎零功能开关。**
`#if SIM_DIFFTEST / SIM_WATCHPOINT / SIM_ITRACE / SIM_MTRACE / SIM_DTRACE / SIM_FTRACE` 只允许出现在：`src/platform/*`、各功能自己的实现文件（`src/cpu/dut.cpp`、`src/monitor/*.cpp`）、trace 子系统自己的文件（`include/core/Trace.hpp`、`src/core/trace.cpp`、`src/utils/disasm.cpp`）、以及**唯一的装配点** `src/core/observers.cpp`。
判据（即冒烟里的 T7，当前实测为空）：

```bash
grep -rn '#if SIM_\(DIFFTEST\|WATCHPOINT\|ITRACE\)' \
  simenv/src/Simulator.cpp simenv/include/Simlator.hpp simenv/src/core/ | grep -vE '//|\*/'   # 应为空
```

**I4 · 配置单点：运行期在 `Config`，编译期在 `simconfig.h`。**
命令行解析只有 `Config::parse` 一处（`src/core/config.cpp`），认不出来就报错；编译期开关只在 `include/simconfig.h` 定义（显式 0/1，配 `-Wundef`），`simenv/Makefile` 只负责把 `make XXX=1` 翻成 `-DSIM_XXX=1`。
判据：

```bash
# 命令行解析 API 只应在 core/config.cpp 出现（注意 sdb 表达式求值里的 atoi 与解析无关）
grep -rn 'getopt_long\|strtoull' simenv/src simenv/include | grep -vE '//|\*/'   # 只应命中 core/config.cpp
grep -rn 'Simlator::instance' simenv/src simenv/include | grep -vE '//|\*/'      # 应为空（只有 s_instance + 两个访问器）
```


### 1.3 被否决的方案（别再提第二遍）

| 方案 | 否决理由 |
|---|---|
| 把 `execute/get_pc/get_gpr/...` 全做成虚函数（"所有方法都虚"） | `execute` 是**引擎策略**，所有平台共用同一份实现；虚化等于"每加一个平台复制一遍主循环"。**虚的边界是"事实来源"（DUT 信号、镜像、时钟），不是"流程"。** |
| 给 simenv 再造一套配置系统（Kconfig / CMake / menuconfig） | 开关就是要 `make ITRACE=1` 一句话、能 grep、能 diff。默认值写在 `simconfig.h` 一个文件里就够。 |
| 运行期支持多平台 / 多 ISA 切换 | 一份二进制只跑一个 `(ISA, 平台)` 组合（由 `-DPLATFORM_*`、`-DTOP_NAME` 决定）；运行期多态买不到收益，只让接口变胖。虚接口的价值在**契约清晰**，所以接口必须小（`IDut` 8 个方法）。 |
| 把 `printf` 全家换成 iostream / 日志库 | 要保住 ANSI 配色与 `PERF_FILE` 的重定向语义（性能报告先写文件再回显终端），换掉的收益远小于风险。 |
| "顺手"删掉 `npc_state->logbuf` 这类怪东西 | 它是监视点打印的"上一条指令"来源，属于**对外可见行为**（逐字节对拍会挂）。只做重构，不改行为；要改行为另开需求。 |

---

## 2. 架构总览

### 2.1 分层与依赖方向

```
        simenv/Makefile ──> Verilator ──> RTL(npc/vsrc/core + ysyxSoC) 编成 C++ 类 VTopNPC / VysyxSoCFull
                                             │  顶层类型只在这里被认识
   sim_main.cpp ── dut_create() ──> src/platform/{npc,SoC}.cpp ──implements──> core/IDut.hpp
        │                                  │  DPI 外壳（extern "C"：npc_pmem_*/mrom_read/…）
        │                                  ▼
        └──> Simlator（引擎，src/Simulator.cpp）──owns──> IDut 实例 + 观察者表 + Config + Tracer
                    │
                    │  每拍：sample() → tick() → notify(observers)
                    ├──> core/Config.hpp      运行期配置（命令行解析的唯一入口）
                    ├──> core/Trace.hpp       统一 trace 环（T1：I/M/D/E 共用一个 mmap 环形文件）
                    ├──> core/Observer.hpp    观察者接口 + 四个工厂声明
                    │       ▲ 装配点：src/core/observers.cpp（全工程唯一知道功能开关的地方）
                    │       └─ difftest(src/cpu/dut.cpp) / watchpoint / itrace / watchdog
                    └──> monitor/sdb/* · memory/* · device/* · utils/*（调试设施与宿主侧内存）
```

- **依赖单向**：`main → core → (IDut, Config)`；`platform/* → core`（只经 `DutHooks` 回调表）；`monitor/* → core`（只经 `Simlator` 的公开接口）。
- `core/` 不 include 任何平台头（无 `verilated.h` / `dut_top.h`），也不算"ISA 实现"——只用 `isa.h` 的常量（`NR_GPR`、`word_t`）。
- 平台地址空间（`SIM_MBASE/SIM_MSIZE/SIM_PC_RESET_OFFSET`）由 `simconfig.h` 按 `-DPLATFORM_NPC/-DPLATFORM_SOC` 提供：这是**编译期常量**，不是 DUT 类型，所以引擎用它们不违反 I1。

### 2.2 一次运行的时间线（argv → GOOD TRAP → atexit）

| # | 位置 | 发生什么 |
|---|---|---|
| 1 | `sim_main.cpp:main` | `Simlator sim(dut_create(argc, argv))`：适配器构造 Verilator 顶层（`Verilated::commandArgs` 在这之前调用，`$value$plusargs` 才有效；SoC 还在这里 `nvboard_bind_all_pins` + `nvboard_init`） |
| 2 | `Simlator::Simlator` | 值成员就绪（`statistic.reset()`、`npc_state{}` 零初始化）；装 `DutHooks`（`fatal_trap` / `ebreak_exit`，`ctx = this`）；登记 `s_instance` |
| 3 | `Simlator::init` | `config.parse(argc, argv)`（**唯一**解析点）→ `tracer.set_prog()` + `tracer.configure(TraceConfig)`（TRACE_* 参数收口，T3）→ `SIM_WAVE` 时 `dut->wave_on(config.vcd_file(), WAVE_SLICE, WAVE_KEEP)` → `attach_observers()`（按编译期开关建观察者表）→ 装 `SIGINT/SIGTERM` 处理与 `atexit` |
| 4 | `init_monitor` | 打印 `Monitor parse Argument …` 与 `Parsed arguments: …` → `init_mem()`（malloc pmem）→ `load_img()`（转投 `IDut::load_image`：npc 装 pmem，SoC 装 FLASH）→ `sim.reset()`（复位时序 + 清统计 + `on_reset()`）→ `init_DUT_state()` → `init_difftest()` → `init_sdb()` → `sim.init_observers()`（ITRACE 在这里加载 capstone；只有 M/D 的构建里没有 ITRACE，改为第一次格式化时惰性加载，`trace_init_disasm()` 幂等）→ `welcome()` |
| 5 | `sdb_mainloop` | 交互式提示符；`--batch` 时相当于立刻 `c`（continue） |
| 6 | `cpu_exec(n)` | 把引擎状态置 `RUNNING`，调 `Simlator::execute(n)` |
| 7 | `Simlator::execute` | 循环 `n` 次 `step()`，直到状态不是 `RUNNING` 或收到信号 |
| 8 | `Simlator::step` 内部 | 见 §2.3：每拍采样 / 推时钟 / 通知观察者 |
| 9 | RTL `ebreak` → DPI `handle_sys_brk` | 转投 `DutHooks::ebreak_exit` → `print_trap_state(cpu, a0)`：`a0==0` 印 **GOOD TRAP**（置 `END`），否则 **BAD TRAP** 并 `exit(-1)` |
| 10 | `exit` 路径 | `atexit(sim_atexit_report)` → `perf_report()`（跑 RTL `$final`，写 `PERF_FILE`）+ `close_wave()`（冲刷 VCD） |

### 2.3 每拍时序（`Simlator::step()`，全工程唯一知道"两段采样"的地方）

```
① dut->sample(snap_commit)            // 沿前：pc / next_pc / inst / fire / in_reset
② retire = !in_reset && fire          //   本拍是否有指令提交
③ dut->tick(1)                        //   沿：clk=1 eval → dump → clk=0 eval →（SoC: nvboard_update）→ dump
④ statistic.cycle_nr++                //   （retire 时 inst_nr++）
⑤ dut->sample(snap)                   // 沿后：新的 pc / next_pc
⑥ for (obs : observers) obs->on_cycle(沿前, 沿后)     // 每拍必调（看门狗靠它数"连续无退休拍"）
⑦ if (retire) for (obs) obs->on_commit(沿前)          // 仅退休拍
⑧ npc_state.current_pc / next_pc = 沿后快照
```

**GPR 不在这两步里采**：`fire/PC_current` 是时钟沿**之前**的提交指示，而 GPR 在沿**上**才写回；
同刻采样会让 difftest 拿"上一次的结果"去比，错一拍。需要寄存器堆时（difftest / sdb / 报告）才调
`IDut::sample_regs()` 刷新（`Simlator::get_gpr()` / `update_DUT_state()`）。

**观察者注册顺序 = 每拍调用顺序**（`src/core/observers.cpp`，与 S3 前 `execute()` 里的代码顺序逐一对应）：

| 顺序 | 观察者 | 实现文件 | 挂的钩子 | 说明 |
|---|---|---|---|---|
| 1 | 看门狗 | `src/monitor/watchdog.cpp` | `on_cycle` / `on_reset` | 无编译期开关，只看运行期阈值 |
| 2 | 差分测试 | `src/cpu/dut.cpp` | `on_commit` | `#if SIM_DIFFTEST` |
| 3 | 监视点 | `src/monitor/sdb/watchpoint.cpp` | `on_commit` | `#if SIM_WATCHPOINT` |
| 4 | 指令 trace | `src/monitor/itrace.cpp` | `on_commit` / `on_init` / `on_report` | `#if SIM_ITRACE` |

> **"监视点在 ITRACE 之前"是有意保留的**：监视点打印的 `npc_state->logbuf` 是**上一条**退休指令的 ITRACE 记录。
> 调换顺序会改变输出（逐字节对拍会挂）——详见 §6.2。


---

## 3. 接口契约

> 四个契约文件（都在 `simenv/include/`）：`core/IDut.hpp`（DUT 边界）、`core/Observer.hpp`（每拍观察者）、`core/Config.hpp`（运行期配置）、`Simlator.hpp`（引擎门面）。
> 约定：**接口里只放"事实来源"，不放"流程"**；每个方法都要能回答"谁在什么时刻调用它"。

### 3.1 `IDut` —— DUT 边界（8 个方法，`core/IDut.hpp`）

| 方法 | 调用时刻 | 调用者 | 要点 |
|---|---|---|---|
| `sample(CoreSnapshot &s)` | 每拍**时钟沿前** | 引擎 `step()` | 只读，不推时钟。填 `pc/next_pc/inst/fire/in_reset` |
| `sample_regs(CoreSnapshot &s)` | 需要寄存器时（边沿**后**） | 引擎 `get_gpr()` / `update_DUT_state()` | 填 `s.gpr[]`；不要每拍调（有成本，且时序上无意义） |
| `tick(uint64_t n)` | 每拍 | 引擎 `clock_tick()` | 推 n 拍：`clk=1 eval → dump → clk=0 eval →`（SoC 额外 `nvboard_update()`）`→ dump` |
| `reset_sequence(const ResetPins &pins = {}, uint64_t hold = kResetHoldCycles)` | 复位 | 引擎 `reset()` | 拉高 `reset` → hold 拍 → 驱动顶层引脚（只有 SoC 有）→ 拉低 → hold 拍 |
| `load_image(const std::string &path)` | `init_monitor` 装载镜像 | monitor → 引擎 `load_image()` | 返回装入字节数；npc 装 pmem，SoC 装 FLASH（**不写** `guest_to_host(RESET_VECTOR)`） |
| `final()` | 进程内**只一次** | `perf_report()` | RTL `$final`（性能报告）；`exit()` 之后不会执行，所以报告要提前跑 |
| `wave_on(const char *path, uint64_t slice_cycles, int keep)` / `wave_off()` | 波形生命周期（`slice_cycles > 0` 时滚动分片，只留最近 `keep` 片，T4） | 引擎 `init()` / `close_wave()` | `SIM_WAVE=0` 时空实现；`wave_off()` 要能在 `atexit` 里被调（幂等由引擎的 `wave_opened` 保证） |

配套的两件东西（同一个头文件里）：

- `struct CoreSnapshot`：字段见 §3.2，是引擎与观察者、调试设施之间**唯一**的数据搬运载体。
- `ResetPins`（`gpio_in/ps2_clk/ps2_data/uart_rx`，默认值即确定电平）+ `constexpr int kNrGpr = 16`、`constexpr uint64_t kResetHoldCycles = 15`。
- 工厂 `std::unique_ptr<IDut> dut_create(int argc, char **argv)`：由 `src/platform/$(PLATFORM).cpp` 实现，`main` 只调它——**`main` 因此不需要认识 Verilator**。

**两条使用注意**（写在头注释里，踩过）：

1. 默认实参绑定在**静态类型**上：引擎一律经 `IDut&` 调用，安全；但对派生类对象直接写 `DutNpc d; d.reset_sequence();` 会编译失败（`override` 不带默认值）——请经 `IDut&` 调用或显式传参。
2. `sample()` 与 `sample_regs()` **不能合并**（沿前 / 沿上时序不同，见 §6.1）。

### 3.2 `CoreSnapshot` —— 每拍快照

| 字段 | 来源信号（RTL） | 采样时刻 | 谁在用 |
|---|---|---|---|
| `pc` / `next_pc` | `PC_current` / `PC_next` | 沿前（提交信息）**和**沿后（新状态）各一份 | 全部：difftest、ITRACE、监视点、看门狗报告、sdb、`npc_state` |
| `inst` | `instruction` | 沿前 | ITRACE 反汇编、difftest 诊断 |
| `fire` | `fire` | 沿前 | 判定"本拍退休"（`retire = !in_reset && fire`） |
| `in_reset` | 引擎驱动的 `reset` 引脚电平 | 沿前 | retire 判定、复位期间抑制副作用 |
| `gpr[kNrGpr]` | `gpr[]` | **仅** `sample_regs()` 时（沿后） | difftest 比对、sdb `info r`、异常报告 |

### 3.3 `CommitObserver` —— 每拍观察者（`core/Observer.hpp`）

```cpp
class CommitObserver {
  virtual void on_init();                       // 功能自己的运行期资源初始化（ITRACE: 加载 capstone）
  virtual void on_report();                     // 追加诊断信息到异常/看门狗报告（ITRACE: dump 指令环）
  virtual void on_reset();                      // 仿真复位：把"随仿真重来"的私有状态清零
  virtual void on_cycle(const CoreSnapshot &before, const CoreSnapshot &after);  // 每拍
  virtual void on_commit(const CoreSnapshot &before);                            // 仅退休拍
};
```

| 钩子 | 调用者 / 时刻 | 典型用途 | 为什么需要它 |
|---|---|---|---|
| `on_cycle` | 引擎 `step()` 第 ⑥ 步，**每拍** | 看门狗数"连续无退休拍" | 卡死时**没有**提交拍，只挂 `on_commit` 会彻底失声 |
| `on_commit` | `step()` 第 ⑦ 步，仅 `retire` 拍 | difftest 比对、监视点扫描、ITRACE 打印 | 功能语义都是"每条指令一次" |
| `on_reset` | `Simlator::reset()` | 看门狗 `idle_cycles = 0` | 观察者私有状态必须随仿真复位归零（S5 的"看门狗复位自愈"也复用它） |
| `on_init` | `Simlator::init_observers()`（`init_monitor` 内，`init_sdb()` 之后、`welcome()` 之前） | ITRACE 加载 capstone | 让 "功能自己的资源初始化" 不露给 monitor；位置固定是因为 `init_disasm()` 会打印 capstone 路径 |
| `on_report` | `Simlator::report_diagnostics()`（`print_watchdog_state` / BAD TRAP 报告内） | 各功能追加自己的诊断信息（T1 起：统一 trace 环的 dump 由引擎先做，不再是 ITRACE 的私有环） | 诊断输出的**位置**属于报告本身，必须在同一层 |

**工厂**（声明集中在 `core/Observer.hpp`，实现在各自文件里按 `#if SIM_XXX` 返回对象或 `nullptr`）：

```cpp
std::unique_ptr<CommitObserver> make_watchdog_observer(Simlator &);    // src/monitor/watchdog.cpp
std::unique_ptr<CommitObserver> make_difftest_observer(Simlator &);    // src/cpu/dut.cpp
std::unique_ptr<CommitObserver> make_watchpoint_observer(Simlator &);  // src/monitor/sdb/watchpoint.cpp
std::unique_ptr<CommitObserver> make_itrace_observer(Simlator &);      // src/monitor/itrace.cpp
```

装配只在 `src/core/observers.cpp` 一处完成（顺序 = §2.3 的表）；引擎拿到的永远是"一串观察者"，不知道任何开关。

### 3.4 `Config` —— 运行期配置（`core/Config.hpp` + `src/core/config.cpp`）

| 命令行写法 | 访问器 | 语义 / 默认 |
|---|---|---|
| 第一个非选项、非 `KEY=value`、非 `+plusarg` 的位置参数 | `img_path()` / `img_name()` | 镜像路径（相对/绝对都收）；`img_name()` = `std::filesystem::path::filename()` |
| `STALL=<n>` | `stall_max()` | 看门狗：连续无退休拍上限；默认 `kDefaultStallCycles = 200000`（0 = 关） |
| `CYCLES=<n>` | `cycle_max()` | 看门狗：总周期上限；默认 0 = 不限 |
| `VCD=<file>` | `vcd_file()` | 波形路径；缺省取环境变量 `VCD_FILE`，再缺省 `waveform.vcd` |
| `TRACE_FILE=<path>` | `trace_cfg().file` | 统一 trace 环的落盘路径（覆盖默认的 `$(BUILD_DIR)/<isa>-<platform>-<prog>.trace`）；环境变量 `TRACE_FILE` 仍是 T1 起的等价写法（T3） |
| `TRACE_KINDS=<IMDE>` | `trace_cfg().kinds` | 只记这些类别（默认 = 编译进来的全部）；字母表在 `trace_kinds_parse()` 一处 |
| `TRACE_FROM_CYCLE=<n>` / `TRACE_FROM_INST=<n>` | `trace_cfg().from_cycle/from_inst` | 丢弃起点之前的记录（默认 0 = 全收） |
| `TRACE_PC=<lo>-<hi>` | `trace_cfg().pc_lo/pc_hi` | 只记 pc 落在区间内的记录（十六进制；写一个地址表示只匹配它） |
| `TRACE_ADDR=<lo>-<hi>` | `trace_cfg().addr_lo/addr_hi` | 只对 M/D 行生效的访存地址过滤 |
| `TRACE_STDOUT=0\|1` | `trace_cfg().to_stdout` | 逐条刷屏（默认 0；I 行有历史回显时不重复打） |
| `TRACE_DUMP=0\|1` | `trace_cfg().dump` | 正常结束时 dump 环到 stdout（默认 0） |
| `WAVE_SLICE=<cycles>` / `WAVE_KEEP=<k>` | `trace_cfg().wave_slice/wave_keep` | 波形滚动分片周期数与保留片数（默认 0 = 单文件 / 4） |
| `-b, --batch` | `batch()` | 批处理（不进交互式 sdb） |
| `-l, --log=FILE` | `log_file()` → `optional` | 日志文件（当前仅记录/打印） |
| `-d, --diff=REF_SO` | `diff_so()` → `optional` | 参考实现（配合 `DIFFTEST=1`） |
| `-p, --port=PORT` | `difftest_port()` | 默认 1234 |
| `-e, --elf=FILE` | `elf_file()` → `optional` | 为将来 FTRACE 预留 |
| `+xxx=yyy` | —— | 放行不解释，交给 RTL 的 `$value$plusargs` |
| `-h, --help` | —— | 打印 usage，退出码 **0** |

**严格性是刻意的**：认不出来的 `KEY=value`、非数字的数值、第二个镜像路径 —— 一律 stderr 报错 + usage + **退出码 1**。
理由是 S4 前"拼错开关名静默按默认值跑"，出现过 `DOG=` / `VCD=` 两个"开关存在但没人拨对"的 bug（详见档案 §6）。

**打印口径**：`init_monitor` 的 `Parsed arguments:` 一行要求"未给出的选项"印成 `(null)`，所以选项存 `std::optional<std::string>`，
用 `Config::c_str_or_null()` 还原成 C 的 `NULL`（glibc 会印 `(null)`），不能直接用空串。

**实现细节**：用 `getopt_long("-bhl:d:p:e:", table, …)`；`'-'` 前缀让**非选项参数**按原顺序以返回值 `1` 回到 `positional()`，
在那里分类（`+plusarg` / `KEY=value` / 镜像）。数值走 `to_uint64` / `to_int`（`strtoull` + 全串校验），不再有 `atoi`。

### 3.5 `Simlator` —— 引擎门面（`Simlator.hpp` + `src/Simulator.cpp`）

| 分组 | 接口 | 说明 |
|---|---|---|
| 单例 | `static Simlator &get_instance()` / `static Simlator *try_instance()` | **"必须有引擎"用前者**（不成立即 `Assert`）；**"可能没有/已析构"用后者**（返回 `nullptr` 自己处理）：`atexit`、RTL 回调、sdb 退出路径 |
| 构造/析构 | `explicit Simlator(std::unique_ptr<IDut>)`，**禁拷贝** | 构造只建立状态 + 装钩子 + 登记单例（**不做**镜像装载/VCD）；析构先解绑钩子再注销单例 |
| 初始化 | `init(argc, argv)` | `Config::parse` →（`SIM_WAVE`）`dut->wave_on` → `attach_observers()` → 信号处理 + `atexit` |
| 驱动 | `execute(n)` / `reset()` / `run()` | `execute` 循环 `step()` 直到状态非 `RUNNING` 或收到信号；`reset()` = 适配器复位时序 + 清统计 + `on_reset()` |
| 快照读取 | `get_pc() / get_pc_next() / get_inst() / get_fire() / in_reset()` | 读**最近一次**采样的快照（不触发采样） |
| 寄存器 | `get_gpr(int)` / `get_gpr(const char *)` | 内部调 `dut->sample_regs()`（沿后刷新）；非法下标/名字返回 `0xdeadbeef` 并报错 |
| 内存 | `mem_read(addr,len)` / `mem_write(addr,len,data)` | 走 `vaddr_read/vaddr_write`（sdb `x`、difftest 用；**不是** RTL 总线） |
| 状态 | `get_state()` / `set_state()`，`perf_report()`，`close_wave()` | 状态：`RUNNING/STOP/ABORT/QUIT/END`；后两者幂等（`atexit` 与析构都会调） |
| 配置 | `get_config()`（**const**，观察者只读阈值）/ `get_img_name()` / `get_img_path()` | |
| trace | `get_tracer()` | T1 起：所有 kind 共用一个 `Tracer`（I/M/D/E 同一个 mmap 环形文件），观察者 `record()`、崩溃/诊断钩子 `dump()` |
| 观察者转发 | `init_observers()` / `report_diagnostics()` | 让 monitor 只说"初始化各功能""追加诊断"，不认识 ITRACE 等具体功能；`report_diagnostics()` 先 `tracer.dump()` 再转发 `on_report()` |
| 内部辅助 | `step()`（私有）/ `clock_tick()`（私有）/ `attach_observers()`（私有）/ `init_DUT_state()` / `update_DUT_state()` / `init_NPC_state()` | `update_DUT_state()` 供 difftest 的 `regcpy` 取 `dut_data` |

**状态成员都是值语义**（S4 收敛）：`CPU_Statistic statistic{}`、`Tracer tracer`（T1 加入）、`Config config`、`DUT_data dut_data{}`、`NPC_State npc_state{}`、`std::unique_ptr<IDut> dut`。
`CoreSnapshot snap` 是 `mutable`（const 访问器 `get_gpr()` 也要刷新寄存器堆）；`snap_commit` 放成员是为了让观察者拿到 `const&`，不必每拍拷贝。

### 3.6 `DutHooks` —— 从板级/内存层回调 core（`core/IDut.hpp` + `src/core/dut_hooks.cpp`）

```cpp
struct DutHooks {
  void *ctx = nullptr;
  void (*fatal_trap)(void *ctx, paddr_t addr, paddr_t mapped_addr) = nullptr;  // 访存映射失败
  void (*ebreak_exit)(void *ctx) = nullptr;                                    // ebreak（退出码 core 自己读 a0）
};
void dut_hooks_install(const DutHooks &);   // 引擎在构造时装、析构时清空
const DutHooks &dut_hooks();                // 板级/内存层调用前必须判空
```

**为什么需要这张表**：DPI 的 `extern "C"` 符号是**链接期**按名字绑定的，函数体没法在运行期换成不同实现；而它们过去直接摸 `Simlator::instance`，
造成"平台层反向依赖引擎"（症状 3）。现在函数体只做转投（`src/memory/pmem.cpp` 里 `handle_mem_access_error` / `handle_sys_brk`），策略留在 core（`src/Simulator.cpp` 的 `hook_fatal_trap` / `hook_ebreak_exit`）。
**不进表的三类**：`npc_pmem_read/write`（npc 的 RAM 就是 core 的 pmem，普通函数直调）、`mrom_read/flash_read`（SoC 外设存储，core 不解码这些地址）、每拍副动作（在 `IDut::tick()` 里）。

### 3.7 `simconfig.h` —— 编译期开关的唯一真相源

| 类别 | 宏 | 由谁选 |
|---|---|---|
| 功能开关 | `SIM_WAVE` `SIM_PERF` `SIM_ITRACE` `SIM_MTRACE` `SIM_DTRACE` `SIM_FTRACE` `SIM_DIFFTEST` `SIM_WATCHPOINT` `SIM_EXPR_TEST` `SIM_RT_CHECK` | 默认值在本文件；`simenv/Makefile` 用 `-DSIM_XXX=$(开关)` 覆盖 |
| 平台地址空间 | `SIM_MBASE` `SIM_MSIZE` `SIM_PC_RESET_OFFSET` | 由 `-DPLATFORM_NPC` / `-DPLATFORM_SOC` 选择（Makefile 的 `PLATFORM_CFLAGS`） |
| ISA 参数 | `SIM_RVE`（1 = RV32E，16 个寄存器）`SIM_ISA64` | 当前固定 riscv32e |
| Trace（T1–T4） | 编译期：`TRACE_RING`（环容量，默认 1024）`SIM_BIN_DIR`（产物目录 = `$(BUILD_DIR)`，trace 环文件默认落这里）；运行期：`TRACE_*` / `WAVE_*`（收在 `core/Config.hpp` 的 `TraceConfig` + `Tracer::configure()`） | `simenv/Makefile` 注入编译期项（`TRACE_RING=<n>` 会进 `BUILD_VARIANT`）；详见 [Trace_guide.md](Trace_guide.md) |

**约定**：每个开关显式定义 0/1，代码用 `#if SIM_XXX`（配 `-Wundef`）——不再有"未定义即关闭"的 `IFDEF()` 魔法（拼错的宏会静默失效，档案 §5.1(b) 有取证）。
`simenv/Makefile` 把开关编进 `BUILD_DIR` 名字（`FEATURE_VARIANT`，如 `build/npc-itrace-wp/`），所以切换开关不会误用旧 `.o`。

---

## 4. 源码速查表

> ★ = 先读这些（推荐顺序见 §4.6）；括号里是当前行数，只作量级参考。

### 4.1 入口与引擎

| 文件 | 职责 | 关键点 / 坑 |
|---|---|---|
| ★ `sim_main.cpp`（17） | `main`：`Simlator sim(dut_create(argc, argv))` → `sim.init()` → `init_monitor()` | 唯一"装配点"，只知道 `dut_create`，不认识 Verilator |
| ★ `include/Simlator.hpp`（173） | 引擎类声明：状态成员、快照、单例、观察者表、`static_assert(NR_GPR == kNrGpr)` | 头里**不含** `verilated.h`/`dut_top.h`；观察者表是 `vector<unique_ptr<CommitObserver>>`，顺序 = 调用顺序 |
| ★ `src/Simulator.cpp`（356） | 引擎实现：`init/execute/step/reset/run`、信号处理、`perf_report/close_wave`、`DutHooks` 的两个策略函数、单例定义、寄存器名表、`isa_reg_*`、`mem_read/write` | `step()` 是全工程唯一"两段采样"处；`perf_report()` 用 `dup2` 把 `$final` 输出重定向到 `PERF_FILE`；`sim_signal_handler` 在 `eval` 中途只置标志 |

### 4.2 契约与装配

| 文件 | 职责 | 关键点 / 坑 |
|---|---|---|
| ★ `include/core/IDut.hpp`（157） | `IDut`（8 方法）+ `CoreSnapshot` + `ResetPins` + `DutHooks` + `dut_create()` | 头注释里记着**5 处对草案的偏差及理由**（tick 合并、final/wave_*、gpr 分开采、钩子表去掉 mem_read、去掉 on_cycle）；默认实参绑定静态类型 |
| ★ `include/core/Observer.hpp`（77） | `CommitObserver`（5 钩子）+ 4 个工厂声明 | 钩子调用时刻写在这里；工厂声明集中一处，关掉功能时返回 `nullptr` |
| ★ `include/core/Config.hpp`（74）+ `src/core/config.cpp`（124） | 运行期配置：命令行解析唯一入口 | `optional` + `c_str_or_null()` 是为了 `(null)` 打印口径；未知参数/非法数值 = usage + 退出码 1 |
| ★ `src/core/observers.cpp`（29） | 观察者装配（4 个工厂 + 顺序） | 顺序 = 每拍调用顺序；"监视点在 ITRACE 之前"不能动 |
| `src/core/dut_hooks.cpp`（24） | `DutHooks` 的存储（`install` / `dut_hooks`） | 默认全 `nullptr`；引擎构造时装、析构前先清空（钩子里存 `this`） |

### 4.3 平台适配器（唯一允许出现 Verilator 类型的地方）

| 文件 | 职责 | 关键点 / 坑 |
|---|---|---|
| ★ `src/platform/npc.cpp`（159） | `TopNPC` 的 `IDut` 实现 + DPI 外壳 `npc_pmem_read/write` | 装镜像 = 直接 `fread` 到 `guest_to_host(RESET_VECTOR)`；RTL 的 RAM 与 sdb/difftest 共用同一份 pmem |
| ★ `src/platform/SoC.cpp`（207） | `ysyxSoCFull` 的 `IDut` 实现 + `mrom[]/flash[]` + DPI `mrom_read/flash_read` + nvboard | 镜像装进 FLASH@`0x30000000`（由 bootloader 搬运），**不**写 `guest_to_host(RESET_VECTOR)`；复位时驱动 `gpio_in/ps2_*/uart_rx`；`tick()` 里 `nvboard_update()` |
| `include/dut_top.h`（25） | `DutTop` 别名 + `DUT_TOP_SIG(rootp, sig)` 层次路径宏 | 顶层类型由 `-DTOP_NAME/-DTOP_HEADER` 注入；两个平台的层次路径不同，`#error` 兜住漏配 |

### 4.4 每拍功能（观察者）与监视器

| 文件 | 职责 | 关键点 / 坑 |
|---|---|---|
| `src/monitor/watchdog.cpp`（60） | 看门狗观察者：两条阈值（`STALL` / `CYCLES`），命中 → `print_watchdog_state` → `exit(-1)` | 挂 `on_cycle`（每拍）而非 `on_commit`；`on_reset()` 把 `idle_cycles` 归零 |
| ★ `include/core/Trace.hpp`（154）+ `src/core/trace.cpp`（480） | **统一 trace 环（T1–T3，v0.4 起文件为纯文本）**：`TraceEntry`（192 B = 191 字符定宽行 + `'\n'`）/`TraceFileHeader`（448 B = 注释行 192 + 计数行 64 + 列名行 192，全是 ASCII）、`Tracer::record/dump/configure/wanted`、`TraceFilter`、`trace_event()`（E 行）、`trace_format_body()`、mmap 环形文件、命名与路径 | **一个环装所有 kind**（I/M/D/E 共用，见 [Trace_guide.md](Trace_guide.md) §2）；落盘文件是**纯 ASCII 定宽文本**（无二进制字段/无 NUL → 可直接 `grep`/编辑器查看，见 Trace_guide.md §3.1）；首次 `record` 才建文件（全关时零副作用）；"编译进来的 kind 集合"在这里算，所以引擎里没有 `#if SIM_*TRACE`；崩溃时靠 mmap 由内核回写，**不需要任何退出钩子**；过滤判在格式化之前（Trace_guide.md §4） |
| `src/monitor/itrace.cpp`（119） | ITRACE 观察者：`on_init` 加载 capstone；`on_commit` 写 `npc_state->logbuf` + 往统一环记一条 `I` | `logbuf` 内容与逐条 stdout 回显都是**历史逐字节基线**（回显由 `Tracer::Record::echo` 在同一时间点原样打印，且 `logbuf` 的写入**无条件**、不受 TRACE_* 过滤影响）；环的 dump 归引擎的 `report_diagnostics()` |
| `src/monitor/mtrace.cpp`（188） | **M 行（访存，T2）**：`mtrace_mem_read/write`（DPI 触发）、`mtrace_dbg_read/write`（`mode=DBG`，宿主调试读） | 触发点是事件不是每拍钩子 → 不走观察者表；`SIM_MTRACE=0` 时是空函数（调用点无需 `#if`）；"取指读"由平台判掉（npc: 读地址 == 当拍 PC）；`inst_nr = statistic.inst_nr + 1`（事件先于该指令退休） |
| `src/monitor/dtrace.cpp`（94） | **D 行（设备，T3）**：`dtrace_mmio_write`（npc 的 UART 写口） | 设备名/基址查 `core/DeviceMap.hpp` 的表，不硬编码；UART 的 `wmask` 是**按字节展开**的 32 位掩码（UART.sv），与 `npc_pmem_write` 的 4 位 strobe 不同口径；SoC 设备在 RTL 内 → 待 T5 |
| `include/core/DeviceMap.hpp`（38）+ `src/device/devicemap.cpp`（58） | **设备/存储地址表（T3）**：`device_lookup` / `device_index` / `dev_kind_name` | 表中区间互不重叠（clint 从 `mtime` 的 `0x02000000` 起算，见 [Trace_guide.md](Trace_guide.md) §5）；`Dev#<idx>` 是表行号（跨进程稳定） |
| `src/utils/disasm.cpp`（90） | capstone 绑定：`trace_init_disasm` / `trace_disassemble`（T1 前是 `InstTracer` 的方法） | 任一 `SIM_*TRACE` 打开才产生符号（`SIM_TRACE_ANY`）；**幂等**初始化（M/D 构建里没有 ITRACE 观察者，第一次格式化时惰性加载）；`CS_ARCH_RISCV` + `CS_MODE_RISCV32` |
| `src/cpu/dut.cpp`（217） | difftest 实现（`init_difftest` / `difftest_step` / `isa_difftest_checkregs`）**及**它的观察者；`SIM_DIFFTEST=0` 时退化成空实现 + 返回 `nullptr` 的工厂 | 全局 `cpu` 与观察者的成员 `cpu` 同名（注释里点明了遮蔽）；`update_DUT_state()` 在 `on_commit` 里先跑（`regcpy` 需要最新 `dut_data`） |
| `src/monitor/sdb/watchpoint.cpp`（163） | 监视点池（32 个）+ `wp_scan_wp` + `WatchPointObserver` | 触发时 `set_state(STOP)` 并打印 `logbuf`（**上一条**退休指令的 ITRACE 记录）；`SIM_WATCHPOINT=0` 时只留 sdb 命令用的池管理 |
| `src/monitor/monitor.cpp`（148） | `init_monitor`（打印参数 → `init_mem` → `load_img` → `reset` → `init_difftest` → `init_sdb` → `init_observers` → welcome → `sdb_mainloop`）、`print_statistic` / `print_trap_state` / `print_watchdog_state` | 这些打印**顺序与内容**都是对外行为（对拍基线）；`load_img()` 只消费 `Config`，不再自己解析 argv |
| `src/monitor/sdb/sdb.cpp`（300） | 交互式调试器：`help/c/q/si/info(r|w|i)/x N EXPR/p EXPR/w EXPR/d NO/b ADDR` | `info r` 走 `isa_reg_display()`；`b` 只登记地址（无真正断点实现）；`--batch` 直接 continue |
| `src/monitor/sdb/expr.cpp`（342） | 表达式求值：十六进制/十进制、`$reg`、`+ - * /`、`== != < <= > >= &&`、括号 | 正则切词 + 递归下降；支持 `$0..$15` 与 `pc` |
| `src/monitor/sdb/elf_parse.cpp`（0） | 空文件（ELF 符号解析占位） | 与 `--elf` / FTRACE 一起来 |
| `include/monitor.h`（13）/ `include/sdb.h`（28） | monitor 与 sdb 的对外声明（`WP` 结构、命令入口） | `monitor.h` 反向 include `Simlator.hpp`（它本来就面向引擎） |

### 4.5 内存、设备、公共头

| 文件 | 职责 | 关键点 / 坑 |
|---|---|---|
| `src/memory/pmem.cpp`（120） | 宿主侧 pmem（`malloc(SIM_MSIZE)`）+ `guest_to_host/host_to_guest` + `paddr_read/pmem_write` + DPI 钩子外壳 | `SIM_RT_CHECK=0` 时非法 `len` 静默返回 0（而不是 `assert`）；SoC 下 `paddr_read` 先看 MROM |
| `src/memory/vmem.cpp`（19） | `vaddr_ifetch/vaddr_read/vaddr_write` | 当前无 MMU：vaddr 直通 paddr（换页表时改这里）；`vaddr_write` 只允许写 pmem |
| `src/device/serial.cpp`（50） | MMIO：`0x1000_0000` 串口输出、`0x0200_0000` RTC；`get_uptime/get_time_internal` | RTC 低/高 32 位两次读要保持一致（`latched_time`）；`get_uptime` 是 `print_statistic` 的耗时来源 |
| ★ `include/common.h`（221） | 类型（`word_t/vaddr_t/paddr_t`、`FMT_*`）、`Log/Trace/Assert/panic/str`、`RESET_VECTOR`、ANSI 宏 | 曾经的 `#include <autoconf.h>` 已删除（I4）；`Assert` 里 `CONFIG_TARGET_AM` 分支也删了 |
| `include/npc.h`（54） | `SIMLOG/SIMERROR/INSTLOG/MEMLOG/IOLOG` 日志宏、DPI 声明 | 日志宏按开关展开成 `((void)0)`（无副作用）；`ALWAYS_RUN`/`SIM_INFO` 是本地小开关 |
| `include/isa.h`（29） | `NR_GPR`（`SIM_RVE` 决定 16/32）、`rv32_reg_name[]`、`DUT_data`（gpr + pc + csr）、`isa_*`、`cpu_exec` | `DUT_data` 是 difftest `regcpy` 的载荷结构（`packed`，`= 0xdeadbeef` 与 C ABI 对齐） |
| `include/simconfig.h`（68） | 编译期开关唯一真相源（见 §3.7） | 只描述仿真器自己，**不 include 任何 NEMU 头** |
| `simenv/tests/run_smoke.sh` | 冒烟回归（双平台 11 例 + 结构检查 T1/T2/T6/T7；`--build` → `PASS=14`，只跑 → 13） | 故意不走 `make ... sim`（避免 tracer 自动提交）；判据 `HIT A GOOD TRAP!` |

### 4.6 读代码的顺序建议

1. `sim_main.cpp`（17 行，先看清装配关系）
2. `include/core/IDut.hpp` + `include/core/Observer.hpp`（两份契约，注释比代码多，动机都写在里面）
3. `include/Simlator.hpp` + `src/Simulator.cpp` 的 `step()/execute()/reset()`（每拍发生了什么）
4. `src/core/observers.cpp` + `src/monitor/watchdog.cpp` + `src/monitor/itrace.cpp`（一个"每拍功能"怎么落地）
5. `src/platform/npc.cpp`（平台细节；SoC 版对照读）

---

## 5. 扩展指南（改哪里）

### 5.1 加一个"每拍功能"（以 FTRACE 为例：函数调用 trace）

按顺序改 5 处，缺一个都编不过或静默失效：

1. **`include/simconfig.h`**：加 `#ifndef SIM_FTRACE / #define SIM_FTRACE 0 / #endif`（显式 0/1）。
2. **`simenv/Makefile`**：加 `FTRACE ?= 0` + 归一化 `override FTRACE := $(if $(filter 1,$(FTRACE)),1,0)` + 放进 `FEATURE_CFLAGS`（`-DSIM_FTRACE=$(FTRACE)`）+ 放进 `FEATURE_VARIANT`（`V_FTRACE`）——**最后一条别忘**，否则切换开关会复用旧 `.o`。
3. **实现文件**：写一个 `class FtraceObserver : public CommitObserver`，并给出工厂的两个分支：
   ```cpp
   #if SIM_FTRACE
   std::unique_ptr<CommitObserver> make_ftrace_observer(Simlator &cpu) { return ...; }
   #else
   std::unique_ptr<CommitObserver> make_ftrace_observer(Simlator &) { return nullptr; }
   #endif
   ```
   需要读引擎状态只用公开接口（`cpu.get_statistic()` / `cpu.get_npc_state()` / `cpu.get_config()`）。
4. **`include/core/Observer.hpp`**：声明工厂（观察者全集集中可见，不新增小头文件）。
5. **`src/core/observers.cpp`**：注册，并**想清楚插在哪个位置**——顺序就是每拍调用顺序，会改变对外可见输出（§6.2）。要读 ITRACE 的 `logbuf` 就得排在 ITRACE 之后；要"比 difftest 更早看到提交"就排前面。
   > 若这个功能要**记 trace**（T1 起的路子）：别自己造环，`cpu.get_tracer().record(rec)` 写进统一环即可（`rec.kind` 取 `TRACE_*`；文本格式见 [Trace_guide.md](Trace_guide.md) §2）。引擎不参与，环的建文件/dump 都是 `Tracer` 的事。

验证：`make -C npc ARCH=riscv32e-npc FTRACE=1 build/npc-ftrace/sim_TopNPC`（目录名随 variant 变），再跑一遍双平台 12 例对拍（默认开关下功能关闭，行为必须逐字节不变）。

### 5.2 加一个平台 / 换一个 Verilator 顶层

| 步骤 | 位置 | 内容 |
|---|---|---|
| 1 | `src/platform/<PLATFORM>.cpp` | 实现 `IDut` 的 8 个方法 + `dut_create` + 自己的 DPI `extern "C"` 外壳（抄 `npc.cpp` 骨架，`SoC.cpp` 是带外设/引脚的完整例子） |
| 2 | `include/dut_top.h` | 加该平台的 `DUT_TOP_SIG(rootp, sig)` 层次路径分支（用 Verilator 生成的头确认路径） |
| 3 | `include/simconfig.h` | 加 `#elif defined(PLATFORM_X)` 的地址空间（`SIM_MBASE/SIM_MSIZE/SIM_PC_RESET_OFFSET`） |
| 4 | `simenv/Makefile` | 加 `ARCH` 分支：`PLATFORM_VFLAGS`（define）、`PLATFORM_CFLAGS`（`-DPLATFORM_X`）、`TOP`/`MODULE`、`VSRCS_EXCLUDE`、`LDFLAGS` |

**不用改**：`src/Simulator.cpp`、`Simlator.hpp`、所有观察者、monitor/sdb —— 这正是 I1 的收益。

### 5.3 加一个运行期参数（命令行开关）

1. `include/core/Config.hpp`：加成员 + 访问器（字符串选项用 `std::optional<std::string>` 以保持 `(null)` 打印口径）。
2. `src/core/config.cpp`：短选项加进 `getopt_long` 的 optstring 与 `table`；`KEY=value` 形式加进 `positional()` 的分支（**必须处理"不认识"**：`bad(...)`）；数值统一走 `to_uint64/to_int`。
3. `usage()`：文案写清默认值与单位（用户只看得到这里）。
4. 调用点：从 `sim.get_config()` 取（**别**再自己解析 argv）。
5. 补专测：未知参数/非法数值/缺少值 三条路径都要报错退出 1；`--help` 退出 0。

### 5.4 加一个 DPI 回调（RTL 调 C++）

- 先问：**要不要碰引擎状态（统计/状态/退出）？**
  - 要 → 进 `DutHooks`：`include/core/IDut.hpp` 加函数指针字段，`src/Simulator.cpp` 写策略函数并在构造时装表；DPI 外壳只转投，且**调用前判空**（`src/memory/pmem.cpp` 是范例）。
  - 不要 → 留在平台适配器（`mrom_read/flash_read`、`npc_pmem_read/write` 就是这样）。
- 外壳必须 `extern "C"`（C ABI，链接期按名字绑定）；函数名与参数列表由 RTL 侧的 `import` 决定，**不要改名**。

### 5.5 加一条 sdb 命令

`src/monitor/sdb/sdb.cpp`：写 `static int cmd_xxx(char *args)`，加进 `cmd_table[]`（`name` / `description` / `handler`），`help` 自动列出。
读内存用 `Simlator::get_instance().mem_read(...)`，读寄存器用 `isa_reg_str2val()` / `cpu.get_gpr()`，**不要**在命令里直接摸 DUT。

### 5.6 禁忌清单（踩过的）

- ❌ 在 `execute()` / `step()` 里加功能分支 —— 那就是已经把 IFDEF 清出去的东西又搬回来。
- ❌ 在 `core/` 里 include `verilated.h` / `dut_top.h` / 平台头。
- ❌ 绕过 `Config` 自己 parse argv（S4 前两份解析口径不同，档案 §6 有记录）。
- ❌ 在观察者里写统计（`statistic` 只由引擎写；观察者只读）。
- ❌ 改打印顺序 / 观察者顺序 / 提示文本"顺手美化"—— 这些是对拍基线，改了就要重新论证等价性。
- ❌ 用裸 `new/delete` 管理引擎状态（值成员或 `unique_ptr`；进程退出路径不走析构）。
- ❌ 用 `exit(0)` 表示"正常结束"——GOOD TRAP 之外的退出码都被冒烟脚本当失败（BAD TRAP `-1` → 255，看门狗 `-1` → 255，信号 `128+n`）。

---

## 6. 关键机制与易踩的坑

> 这一章是"不问就会踩"的部分。每条都对应源代码里的一段注释或一次真实的 bug。

### 6.1 为什么每拍采样两次，而且 GPR 要单独采

RTL 时序（`npc/vsrc/miniRV`）：

- `fire` / `PC_current` 表达的是**本拍上升沿将要发生**的提交（沿**之前**稳定）；
- GPR 与 PC 是在**上升沿上**被更新的；
- 所以"沿前采一遍（提交信息）"+"沿后采一遍（新 PC）"是唯一自洽的做法。
- 若把 `gpr[]` 也放进每拍 `sample()`，difftest 就会拿**上一次**的寄存器值去和 NEMU 的本条指令结果比 → 恒错一拍。
  因此 `sample_regs()` 只在 difftest / sdb / 报告需要时调用（`Simlator::get_gpr()`、`update_DUT_state()`）。

### 6.2 观察者顺序，以及 `logbuf` 里的"上一条"

`logbuf`（`NPC_State::logbuf`，128 字节）由 ITRACE 在 `on_commit` 里写成本拍退休指令的文本。而**监视点排在 ITRACE 之前**（§2.3），
所以 `wp_scan_wp()` 读到的是**上一条**退休指令的记录——这是 S3 前就存在的行为，**不是 bug，不要"修"**（改了会破坏逐字节对拍）。
同理，看门狗的报告里 PC 取的是"沿后 PC"，也是既定行为。

### 6.3 退出路径：`exit()` 不走析构

- `main` 里的 `Simlator` 是栈对象，但 `exit()` / 信号退出**不会**执行它的析构 → 波形不会冲刷、RTL `$final` 不会跑。
  所以 `init()` 里注册了 `atexit(sim_atexit_report)`：`perf_report()` + `close_wave()`。
- 两个函数必须**幂等**：`perf_report()` 用 `finalized` 记账（RTL 的 `$final` 进程内只能跑一次），`close_wave()` 用 `wave_opened` 记账。
- `atexit` 时引擎可能已经析构（正常返回路径）→ 走 `Simlator::try_instance()` 判空。
- `perf_report()` 里为了把 `$display` 的输出写进 `PERF_FILE`，用 `dup2` 把 fd 1 临时指向文件、结束后回显终端——所以别在这里改成 iostream。
- 信号：`SIGINT` 在时钟推进期间只置 `volatile sig_atomic_t` 标志（在 `eval` 中途读计数器会拿到半拍状态），由 `execute()` 在**两拍之间**收尾并以 `128+sig` 退出。

### 6.4 复位语义

```cpp
// IDut 实现里（两个平台一致）
reset = 1; tick(15);          // SoC 在这里驱动 gpio_in/ps2_*/uart_rx 的确定电平
reset = 0; tick(15);          // kResetHoldCycles = 15
// 引擎侧
Simlator::reset(): sim_state = RUNNING; dut->reset_sequence(); statistic.reset();
                   for (obs) obs->on_reset(); statistic.boot_time = get_time_internal();
```

- 调用时机刻意排在**装载镜像之后**（`init_monitor` 里 `load_img()` → `sim.reset()`），这样复位结束后第一拍就能取到真实指令。
- `reset()` **不**重新装载镜像；`reset()` 会清空统计（`inst_nr/cycle_nr/...`）。
- 观察者的私有状态（看门狗的 `idle_cycles`）靠 `on_reset()` 归零——S5 的"看门狗命中后自愈复位"就是复用 `reset_sequence()` + `on_reset()`。

### 6.5 看门狗：两条阈值

| 阈值 | 判据 | 典型场景 | 关闭方式 |
|---|---|---|---|
| `STALL=<n>`（默认 200000） | 连续 n 拍没有指令退休 | 核内状态机卡死、总线无响应、非法指令空转 | `STALL=0` |
| `CYCLES=<n>`（默认 0） | 总周期数 ≥ n | 还在退休但已经跑飞（死循环） | `CYCLES=0`（默认就是关） |

- 默认 200000 的依据：合法访存的最坏等待只有几百拍（SoC 的 XIP 读 FLASH 平均 287 拍），留了约 3 个数量级余量。
- 命中 → `print_watchdog_state()`：置 `ABORT` → **先** `perf_report()`（`exit()` 之后 `$final` 不会跑）→ 打印 PC/统计/调参提示 → `isa_reg_display()` → `report_diagnostics()`（先是 `Tracer::dump()` 打统一 trace 环的最后 N 条，再转发各观察者的 `on_report()`）→ `exit(-1)`（退出码 255）。
- 看门狗挂在 `on_cycle`（每拍），所以"卡死"也能被抓到；`on_commit` 在卡死时永远不触发。

### 6.6 波形与"配置解析晚于使用"的坑

- 波形路径优先级：`VCD=<file>`（命令行）> `VCD_FILE`（环境变量，`simenv/Makefile` 会传）> `waveform.vcd`。
- **打开时机必须在 `Config::parse()` 之后**：S4 前 `wave_on()` 写在构造函数里（此时只看得到环境变量），于是命令行 `VCD=` 永远不生效、
  文件还会落在**仓库根目录**（`waveform.vcd`）。现在两者都能生效（实测 7.2MB 的 VCD 写到指定路径）。
- VCD 在**每个半沿** dump 一次（`clk=1` 后、`clk=0` 后），时间戳逐半沿递增——与 S2 前的 `sim_tick` 语义一致，别改成"每拍一次"。
- `TRACE=1` 才编入波形代码；跑长程序时 VCD 会迅速膨胀（默认关闭）。
- **滚动分片（T4）**：`WAVE_SLICE=<cycles>` 时每 N 拍 `openNext(true)` 换新片，`WAVE_KEEP=<k>` 只留最近 k 片（删更旧的）。
  片名固定 `<VCD 去扩展名>_cat0000.vcd`、`_cat0001.vcd`…：Verilator 的 `openNext(true)` 只在"当前名字末尾已带 `_catNNNN`"时递增序号
  （`verilated_vcd_c.cpp` 的 `openNextImp`），所以适配器**先自己种一个 `_cat0000`** 再 open，片子名字才整齐。
  每个新片自带 `constDump + fullDump`（完整初值）→ 可单独用 GTKWave 打开（实测用 `vcd2fst` 逐片严格解析通过）。
  分片逻辑放在**平台适配器**里（`src/platform/{npc,SoC}.cpp` 各一份）：Verilator 的 VCD 类型与命名规则只允许出现在适配器（红线 1）；
  默认 `WAVE_SLICE=0` = 单文件，行为与 S2 前完全一致。片数上限 10000（Verilator 的序号是 4 位十进制，超过会回绕）。

### 6.7 三张内存面孔

| 存储 | 位置 | 谁在用 | 说明 |
|---|---|---|---|
| `pmem` | core `src/memory/pmem.cpp`（`malloc(SIM_MSIZE)`） | npc：RTL 的 RAM 本体（DPI `npc_pmem_read/write`）；SoC：只是主机侧镜像 | `guest_to_host()` 的**前提**是 `in_pmem()`，越界直接 `Assert` |
| `mrom[]` | SoC 适配器（4KB @ `0x20000000`） | SoC 启动代码（DPI `mrom_read`） | core 只在 `paddr_read()` 里特判 MROM 给 sdb 用 |
| `flash[]` | SoC 适配器（`0x30000000`，256MB，XIP） | 程序镜像与数据（DPI `flash_read`，传的是 flash 内索引） | SoC 的 `load_image()` 装的是 flash，**不写** `guest_to_host(RESET_VECTOR)` |

推论：**别用 `guest_to_host()` 去访问 MROM/FLASH**；SoC 上"内存里有没有我的程序"要看 flash，不是 pmem。

### 6.8 构建产物的坑

- `$(SIM_BIN)` 的依赖里**已包含 `simenv/include/**/*.h(pp)`**（S1 之前没有，导致改头文件被判"已是最新"→ 跑到旧二进制、假通过）。不信就删 `simenv/build/<variant>/` 重编。
- **删/改名** `simenv/include` 下的头文件时，旧 obj 目录里的 `.d` 仍指向老路径 → verilator 报"没有规则可制作目标 …"。处理：`rm -rf $(OBJ_DIR)`（删 `simenv/build/<variant>/`）再编。
- 开关进 `BUILD_DIR` 名字（`FEATURE_VARIANT`）：`build/npc` / `build/npc-itrace-wp` / `build/SoC-diff` …，所以切换开关不会误用旧 `.o`。
- 别忘了**不要用 `make ... sim`**：它会触发 ysyx tracer 自动提交。
- 冒烟里的 T6 就是检查"二进制确实比源码新"。

### 6.9 单例与对象的生命周期

- `Simlator` 只允许一个实例（构造时 `Assert(s_instance == nullptr)`）；`s_instance` 由构造登记、析构注销。
- 访问分两种：`get_instance()`（"必须有引擎"：monitor / sdb / difftest / 监视点）与 `try_instance()`（"可能没有或已析构"：`atexit` 回调、RTL DPI 回调、`cpu_exec`、`isa_reg_str2val`）。
- `main` 里 `Simlator` 是**栈对象**：正常返回时析构会发生（`close_wave()` → 解绑钩子 → 注销单例 → 成员逆序析构，其中观察者表先于 `dut` 释放）。
  但绝大多数结束路径是 `exit()` —— **不走析构**，所以 `perf_report/close_wave` 有 `atexit` 兜底（§6.3）。
- `DutHooks` 里存着 `this`：析构的第一步就是 `dut_hooks_install(DutHooks())` 解绑，避免悬空 `ctx`。

### 6.10 怎么证明"重构没改行为"（逐用例对拍）

冒烟的 `PASS` 只能证明"还能跑"，证明**等价**要用对拍：

1. 重构前（基线）与重构后各跑同一组镜像（当前基线集：npc/SoC × `dummy/sum/fib/crc32/mersenne/prime`，共 12 例），把 stdout 存成 `.log`。
2. **归一化**只允许抹掉 4 类"本来就该变"的东西：ANSI 颜色码、`Log` 宏的 `[文件:行号 函数]` 前缀、堆地址、`Build time`、perf 输出路径；其余必须逐字节一致。
3. 归一化后 `diff` 全绿才算通过。

两个必须知道的护栏（S3/S4 踩过，详见档案 §8）：

- 归一化的前缀正则要能匹配**本仓库路径**：`^\[[^]]*:[0-9]+ [^]]*\] `（旧正则的字符类漏了 `-`，从来没生效，一改行号就 12 例齐报 DIFF）。
- **归一化结果为空要直接判 FAIL**（脚本没有可执行位、`./norm.sh` 静默失败时，"两个空文件相比"也是 IDENTICAL → 假绿）。

---

## 7. 术语表

| 术语 | 含义 |
|---|---|
| **DUT** | Device Under Test：这里指 Verilator 编出来的 RTL 模型（`VTopNPC` / `VysyxSoCFull`） |
| **适配器** | `src/platform/<PLATFORM>.cpp`：把某个顶端口的信号/时钟/复位/镜像/DPI 映射到 `IDut` 接口 |
| **快照（CoreSnapshot）** | 某一时刻从 RTL 读到的核状态（pc/next_pc/inst/fire/in_reset[/gpr]），是引擎与观察者之间的唯一数据载体 |
| **提交 / retire** | 本拍有指令被核接收（`fire && !in_reset`）；统计里 `inst_nr`、各观察者的 `on_commit` 都以它为准 |
| **观察者（CommitObserver）** | 挂在每拍上的功能实现（difftest / 监视点 / ITRACE / 看门狗）；引擎不认识它们的具体类型 |
| **`npc` / `SoC` 平台** | 两个 Verilator 顶层：`TopNPC`（核直连主机侧 RAM）与 `ysyxSoCFull`（SoC 内 UART/FLASH/MROM + nvboard） |
| **DPI** | Verilator 的 C 接口（`extern "C"`）：RTL 调 C++ 函数（`npc_pmem_read`、`handle_sys_brk`、`mrom_read`…） |
| **XIP** | eXecute In Place：SoC 上代码直接在 FLASH 里执行（`flash_read` 平均 287 拍，是看门狗默认阈值的主要依据） |
| **ITRACE** | 指令 trace：每条退休指令反汇编→写 `logbuf` + 打印一行 + 往统一 trace 环记一条 `I` 行 |
| **统一 trace 环（Tracer，T1）** | 一个 mmap 环形文件（header 256 B + `TRACE_RING`×192 B）承载 `I/M/D/E` 全部记录；崩溃/看门狗/BAD TRAP 时由引擎 dump"最后 N 条"，现场自带时间顺序 |
| **M / D / E 行（T2–T4）** | `M` = DUT 访存（DPI 触发，含 `mode=DBG` 的宿主调试读）；`D` = 设备访问（查 `DeviceMap`）；`E` = 事件（difftest 失配 / 看门狗 / 监视点 / BAD TRAP / 致命 MMIO）——三者的触发点都是事件而不是每拍钩子 |
| **WaveTrace（T4）** | `WAVE_SLICE`/`WAVE_KEEP` 控制的 VCD 滚动分片：崩溃时"最后一段波形"= 最后一片，且每片可独立打开 |
| **difftest** | 差分测试：每条指令后把 DUT 的寄存器/PC 与参考实现（NEMU，`--diff=REF_SO`）比对 |
| **监视点（watchpoint）** | sdb 里对表达式取样，值变化即停下（`set_state(STOP)`）并打印触发信息 |
| **看门狗** | 两条阈值（`STALL` / `CYCLES`），命中即打印诊断并 `exit(-1)`；S5 要给它加"复位自愈 + 程序喂狗" |
| **GOOD / BAD TRAP** | `ebreak` 的退出码语义：`a0 == 0` 打印 `HIT A GOOD TRAP!`，否则 `HIT A BAD TRAP!` 并退出 |
| **tracer / `make sim`** | ysyx 工程自带的提交追踪：`make ... sim` 会切分支自动 `git add -A` 提交，所以开发期间一律避开 |





