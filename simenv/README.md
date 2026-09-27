# simenv：NPC 仿真环境重构设计（草案 v0）

> 分支 `sim`（自 `main@7b529ca3` 切出）｜进度：**S0 完成**（npc+SoC 双平台冒烟 11/11 通过）｜下一步：S1 DUT 边界
> 本文是重构的"合同"：先把分层与接口对齐，再动代码；意见不同直接改本文。

## 1. 为什么要重构（现状症状）

`npc/sim/miniRV/` 一个目录里塞了 4 类职责，且互相双向依赖：

| 现有文件 | 实际承担 | 应归属 |
|---|---|---|
| `src/NPC.cpp` | 引擎循环 `execute/clock_tick/reset`、看门狗、ISA 寄存器名表、配置解析 | core + isa |
| `include/Simlator.hpp` | 引擎头 + 平台信号访问（`DUT_CPU_SIG(top->rootp, ...)`）+ 配置/统计结构 | core + dut |
| `src/platform/{npc,SoC}.cpp` | DPI 钩子、内存模型、镜像装载、复位引脚 | dut/npc、dut/soc |
| `src/memory/*`、`src/device/*` | 访存/串口，且直接反调 `Simlator::instance` | dut 提供、core 消费 |
| `src/monitor/*` | sdb、difftest、反汇编、trap/看门狗打印 | debug + isa |

具体症状（都是耦合的直接后果）：

1. **引擎看得见平台信号**：`include/Simlator.hpp:150-153` 直接写死 `DUT_CPU_SIG(top->rootp, PC_current)` 等层次化路径；换平台/ISA 要改引擎头文件。
2. **主循环堆特性 IFDEF**：`src/NPC.cpp` 的 `execute()` 里 difftest、watchpoint、看门狗各插一段 → 每加一个功能都要改引擎。
3. **平台层反调引擎单例**：`src/memory/pmem.cpp:83-96` 的 DPI 回调里直接 `Simlator::instance->set_state(...)`、`exit(-1)` → 平台与引擎双向依赖，无法单独测试。
4. **C 风格配置解析**：`include/Simlator.hpp:70-82` 用 `char*`+`strncmp`+`atoi/strtoull`，**未知参数静默忽略**（`KEY=value` 曾被误判为镜像路径正是这个设计放大的）。
5. **所有权模糊**：`statistic/config/dut_data/npc_state` 裸指针 `new/delete`，而所有 `exit()` 路径都不走析构。
6. **复位/统计语义不清**：`reset()` 会把统计整体清零、无条件把状态设成 RUNNING（详见看门狗重构的讨论记录）。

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
│   ├── dut/npc/              # Verilator top=TopMiniRV：信号快照、DPI 钩子、RAM/UART、复位引脚、镜像
│   ├── dut/soc/              # Verilator top=ysyxSoCFull：MROM/FLASH XIP、nvboard、复位引脚、镜像
│   └── debug/                # sdb / difftest / watchpoint（feature 层 = 观察者实现）
└── build/                    # 共享 make 片段（`npc/Makefile` include 它）
```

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
    virtual void reset_sequence(ResetPins &pins) = 0;  // 复位时序：保持多少拍 + 引脚默认值
    virtual void tick_platform() = 0;                  // 每拍副动作：nvboard_update / 串口
    virtual void load_image(const std::string &path) = 0;
};
```

### 3.2 为什么不是"所有方法都虚"（对 Idea 1 的修正）

- `execute/clock_tick/看门狗/统计/退出/difftest 编排` 是**引擎策略**，所有平台共用**同一份实现**。把它们做成虚函数，等于"每加一个平台就复制一遍主循环"，恰好是这次要消除的重复。**虚的边界应该是"事实来源"（DUT 信号、ISA 名字表），不是"流程"。**
- `get_filename/parse` 与 ISA/平台**无关** → 属于 `Config`（值语义类），不该进接口。
- 把 `virtual get_pc()/get_gpr(i)/get_inst()/get_fire()` 换成**每拍一次 `sample()`**：虚调用从"每拍 N 次"降到 1 次，且 ITRACE / difftest / watchpoint / sdb / 看门狗**共用同一份快照**（单一事实来源，不再出现"这里读提交前、那里读提交后"的口径漂移）。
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

## 5. 迁移阶段（每阶段必须"双平台跑通"才进下一阶段）

- **S0（本次）纯搬家**：`npc/sim/miniRV/{include,src,sim_main.cpp}` → `simenv/`，只改 `npc/Makefile` 的 `SIM_DIR`/`INC_PATH`，**零逻辑改动**，可随时回退。
- **S1 DUT 边界**：`Simlator` 里所有 `DUT_CPU_SIG` 消失 → `IDut::sample()`；`src/dut/{npc,soc}/` 落地，DPI 钩子改成注册到 core 的钩子表（不再直接摸单例）。
- **S2 观察者化**：difftest / watchpoint / ITRACE / 统计 / 看门狗迁成 observer，`execute()` 瘦身成 3 行。
- **S3 风格与接口清理**：`Config` 类（`std::string`/`std::optional`，**未知参数报错**）、`std::filesystem::path` 取文件名、所有权（值语义/`unique_ptr`）、单例收敛、虚接口定型。
- **S4 需求落地**：看门狗"复位自愈 + 程序喂狗"在新架构上实现（替代在旧代码上打补丁）。
- 构建入口：**S0~S3 期间 `npc/Makefile` 仍是唯一入口**（AM 的 `abstract-machine/scripts/platform/{npc,SoC}.mk` 的 `run:` 会调 `$(MAKE) -C $(NPC_HOME) ... sim`），S3 之后再讨论要不要把入口也搬到 `simenv/Makefile`（一次只改一件事）。
- `npc/sim/digital/*`（板级示例，当前 Makefile 未引用）本轮不动，确认归属后再搬。

## 6. 明确"不做"的事

- DPI 回调必须保持 `extern "C"`（Verilator DPI 是 C ABI）：`npc_pmem_read/write`、`mmio_write`、`handle_sys_brk`、`handle_mem_access_error`、`mrom_read`、`flash_read`。
- `atexit`/`signal(SIGINT)` 保持 C 风格；signal handler 内只做 async-signal-safe 操作。
- 不把 `printf` 家庭风格全换 iostream：要保住 ANSI 配色与 `PERF_FILE` 的文件重定向行为（`src/NPC.cpp:41-55`）。
- 不动 `npc/vsrc`（RTL）与 `abstract-machine/`（除 S4 的明确需求）。

## 7. 回归验证（每阶段都跑）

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
> 后续在 `simenv/tests/run_smoke.sh` 固化：跑若干 cpu-test（npc）+ amtest（SoC）并比对关键输出。


