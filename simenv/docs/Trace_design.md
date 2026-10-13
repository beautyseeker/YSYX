# Trace 设计（simenv）

> **状态**：v0.5（2026-10-03）。**T1–T4 已交付并实测**（证据见 §11 与 [refactor-history.md](refactor-history.md) §10）。
> 落地时对本文档的订正/偏差都标了「**T2/T3/T4 订正**」，逐条可查。
> **v0.4 订正（格式修正）**：环文件改成**纯文本定宽行**（v1 把结构化字段堆在每槽前 32 B，导致文件不能
> `cat`/`grep`、编辑器里是乱码，违反 §1 第 1 条）。新布局见 §4.1，决策 #12 的订正见 §10。
> **v0.5 订正（可读性与窗口）**：① 文件头加**列名行**（第 3 行，头 256 B → 448 B），`dump()` 也带一份（§3.1/§4.1/§4.4）；
> ② 第 6/7 列（`body`/`note`）**逐列对齐**（body 定宽 26 → note 固定第 68 列，§3.1）；
> ③ **默认不回显 stdout**（`TRACE_STDOUT=0` 也管 `ITRACE=1` 的历史回显，§3.5）；
> ④ 过滤窗口补**上界** `TRACE_TO_CYCLE/TRACE_TO_INST`（闭区间，§3.4）。证据见 §11「v0.5 交付证据」。
> **§10 的 12 条已敲定**（决策表见 §10；其中 #11 改为“彻底移除旧 TRACE 逻辑”）；看不懂的 4 条见 §14 白话解释。
> 实施顺序与验收判据在 §11。

仿真器的 trace 不是"日志越多越好"，而是**崩溃时能回答"最后发生了什么"**：

1. 一条记录一行、定长定列、无颜色码，可 `grep` / `awk` / `sort`；**且文件本身就是纯文本**
   （直接在编辑器里看/搜，不需要专用脚本看日志 —— 所以环里**不许**放二进制字段）；
2. 只保留最近 N 条（环形），N 与开关在编译期定；
3. **崩溃时不需要任何 flush 就能保住现场**（这是选 mmap 落盘的决定性理由）；
4. 崩溃现场 = 最后 N 条里 `I/M/D/E` 的**交错顺序**，而不是按类型分文件。

- 产物：`<isa>-<platform>-<prog>.trace`，落在**程序所在目录**（= `$(BUILD_DIR)`）。
- 覆盖：`I` 指令 / `M` 访存 / `D` 设备 / `E` 事件（本设计新增）/ `F` 函数（延后）；`S` 系统调用暂不做。
- 相关文档：[DESIGN.md](DESIGN.md)（分层与接口契约）、[DIFFTEST.md](DIFFTEST.md)（差分测试）、[refactor-history.md](refactor-history.md) §8（对拍纪律）。

## 0. 现状速览（2026-10-01 读码/实测）

| 环节 | 现状 | 证据 |
|---|---|---|
| 每拍插槽 | 已有：观察者 5 钩子（`on_init/on_report/on_reset/on_cycle/on_commit`），工厂关掉时返回 `nullptr`，**装配点全工程唯一** | `include/core/Observer.hpp`、`src/core/observers.cpp` |
| ITRACE | **已实现**：每条退休指令 `printf` 到 stdout + 写 `npc_state.logbuf[128]`（监视点读）+ 私有 16 条指令环，`on_report` 时 dump | `src/monitor/itrace.cpp`、`include/monitor/itrace.hpp`（`IRING_SIZE=16`）、`src/monitor/monitor.cpp:58-73` |
| MTRACE/DTRACE/FTRACE | **只有宏与占位**：`SIM_*` 开关、`Makefile` 的 `-mtrace/-dtrace/-ftrace` variant 目录、`npc.h` 的 `MEMLOG/IOLOG/INSTLOG` printf 宏；无实现、无调用方（唯一例外 `device/serial.cpp:30` 用了 `IOLOG`） | `include/simconfig.h:28-36`、`Makefile:27-59`、`include/npc.h:23-46` |
| 宿主访存钩子（npc） | **已有且信息齐全**：DPI `npc_pmem_read(raddr)` / `npc_pmem_write(waddr,wdata,wmask)` | `src/platform/npc.cpp:136-147`；RTL 侧 `npc/vsrc/core/RAM.sv:1-2` |
| 宿主设备钩子（npc UART） | **已有**：DPI `mmio_write(addr,data,wmask)`，里面**已经在调 `difftest_skip_ref()`**（DTRACE 与 difftest 共用同一个点） | `src/device/serial.cpp:7-38`；RTL 侧 `npc/vsrc/core/UART.sv:94-98` |
| npc CLINT | mtime 读只调 `difftest_skip_ref()`，宿主看不到地址/数据 | `npc/vsrc/core/Timer.sv:1`、`npc/vsrc/core/ClintXbar.sv:11-12` |
| SoC 侧 | DRAM 在 RTL 内（宿主不可见）；宿主只看得到 FLASH/MROM 与 nvboard 引脚 | `src/platform/SoC.cpp:29-35,138-140,193-206` |
| 取 RTL 内部事实的通道 | 已有：RTL 用 `/* verilator public_flat_rd */` 暴露调试信号，宿主用 `DUT_CPU_SIG(rootp, sig)` 读 | `npc/vsrc/core/ysyx_26020061.sv:82-88`、`include/dut_top.h:16-23`、生成物 `build/npc/obj/TopNPC/VTopNPC___024root.h:81,83,99` |
| 波形能力 | Verilator 原生支持滚动分片：`openNext(bool)` / `rolloverSize(bytes)`，且每个新片 `fullDump(true)`（自带完整初值，可独立打开）；`--autoflush` 已开 | `verilated_vcd_c.cpp:135-190,182`、`verilated_vcd_c.h:120,286`、`Makefile:129-131` |
| 命令行 | 单点解析 `Config::parse`；`Parsed arguments:` 行 + `VCD=` / `KEY=value` 约定 | `include/core/Config.hpp`、`src/core/config.cpp:40-116` |
| 规模感受 | dummy = 555 inst / 2485 cycles（CPI 4.48）；prime = 53108 inst / 212509 cycles（CPI 4.00） | 本轮实测（`PERF_FILE=/tmp/x.perf`） |

> **T2 订正**：上表是 **T1 前**的现状快照。T2–T4 之后：`MTRACE/DTRACE` 有实现（§3.2/§8），`SIM_MTRACE/SIM_DTRACE` 不再是空壳；
> 判"取指读 vs 数据读"的实验（T0）在 §3.3 给出了实测数据；npc 侧宿主可见的设备口只有 UART 写（`mmio_write`），SoC 侧仍待 T5。

结论：**结构已经就位（观察者 + 唯一装配点 + 平台边界），缺的是"统一记录基础设施"和"数据来源"**，不需要重构。

## 1. 结论速览（本设计的三个判断）

1. **不重构，只补齐 + 收敛（且不留双轨）**：新增 1 个基础设施类 + 3~4 个观察者 + 1 张设备表 + 参数；**旧 ITRACE 的私有环与打印逻辑整体删除**（`InstTracer` / `iring_buf[16][256]` / `push_irring()` / `print_irring()`），全部收进 `Tracer`（决策 #11，落地口径见 §10.1）。
2. **抽象成 `Tracer` 类、作为引擎值成员——方向对，但要拆两层**：
   - `Tracer`（**机制**）：环形缓冲、落盘、过滤、格式化入口、dump；**无编译期开关**（永远编译进来，没人 `emit` 就是零开销）。
   - 各 kind 的**语义**（什么时刻记录什么）：`I`（与将来的 `F`）是 `CommitObserver`；`M`/`D`/`E` 的触发点是**事件**
     （平台 DPI 外壳 / 各诊断点）而不是每拍钩子，所以它们**不走观察者列表**（§2.2 的"触发点"列已经说明了为什么）。
     > **T2/T3 订正**：T1 时这里写的是"`TraceObserver` × N，各一个 `CommitObserver`"。落地时按触发点分了两类：
     > 每拍的（I/F）用观察者；事件驱动的（M/D/E）在各自的发生点直接调 `Tracer::record()` / `trace_event()`。
     > 装配点仍然只有"一处"的概念：I 在 `src/core/observers.cpp`，M/D 在平台适配器的 DPI 外壳，E 在各自的诊断点
     > （`docs/Trace_design.md` §8 第 5–6 行）。硬造两个空观察者只为"形式统一"是负担，不做。
   - 为什么是引擎成员而不是各观察者私有：**多类 trace 必须共享同一条交错时间线**（崩溃现场的价值就在于先后关系）；且"落盘/dump"要挂在引擎已有钩点上。
3. **Strace 暂不做**：AM 上 `ecall` 由 RTL/CSR 处理，没有 OS 级 syscall；连 kind 字母都先不占，等接 NEMU/OS 时由"被 trace 的 OS"定义 payload。

## 2. 总体设计

### 2.1 两层结构

```
                +-------------- 引擎（src/Simulator.cpp） ---------------+
                | step(): sample -> tick -> 计数 -> sample -> notify     |
                | 值成员:  Tracer tracer;      （将来: Perf perf;）       |
                +------^------------------------------^-----------------+
                       | emit(kind, ...)              | dump()/flush()
    +------------------+----------------+   +---------+-------------------+
    | TraceObserver x N（每拍语义）      |   | 引擎钩子                     |
    | itrace / mtrace / dtrace /        |   | report_diagnostics()（崩溃/  |
    | ftrace / event                    |   | 看门狗/异常） perf_report()  |
    +------------------+----------------+   +-----------------------------+
                       | 数据来源
    +------------------+--------------------------------------------------+
    | npc: DPI(npc_pmem_*, mmio_write) + snap                             |
    | SoC: DPI(flash_read, mrom_read) + nvboard + snap（DRAM 待 tap）      |
    +---------------------------------------------------------------------+
```

### 2.2 数据流（谁在什么时刻写记录）

| 记录 | 触发点 | 数据来源 | 备注 |
|---|---|---|---|
| `I` | `on_commit`（仅退休拍：`before.fire && !before.in_reset`） | `CoreSnapshot before`（pc/inst）+ capstone 反汇编 | 与现有 ITRACE **同一时刻、同一份数据**，口径不许漂移；`npc_state.logbuf` 仍照写（监视点契约，`src/monitor/sdb/watchpoint.cpp:100`） |
| `M` | DPI 访存调用（npc）或总线 tap（SoC，待定） | DPI 实参（addr/data/mask）+ 当拍"在飞指令"快照 | 相关性见 §3.3 |
| `D` | DPI 设备访问（npc：`mmio_write` 等） | DPI 实参 + 设备表（name/base） | 顺带标注是否触发 `skip_ref` |
| `E` | 各诊断点：difftest mismatch / 监视点命中 / 看门狗 / `BAD TRAP` / MMIO 致命 | 各处已有上下文 | **新增类别**，价值最高（见 §3.2） |
| `F` | 函数进入/返回（延后） | `--elf` 符号表（`src/monitor/sdb/elf_parse.cpp` 目前是空文件） | 延后 |

### 2.3 引擎挂点与生命周期

- `Simlator` 增一个值成员 `Tracer tracer;`（与 `statistic` 同级）；**引擎里不出现任何 `#if SIM_<trace>`**（红线 1 不破）。
- 观察者经引擎公开访问器取它：`cpu.get_tracer().record(...)`（与 `get_statistic()` 同风格）。
- `Tracer` 无编译期开关；**所有 kind 都关闭时没有任何人 `emit`，也就不会创建文件**（默认跑法零副作用）。
- 复位：`on_reset()` 把"计数类"状态归零（当前 ITRACE 无状态；将来 FTRACE 的调用深度要归零）。
- 结束/崩溃：`report_diagnostics()`（已有转发点）→ dump；`perf_report()`（`Simulator.cpp:32-60`）→ 校验/收尾。

## 3. 记录格式规范

### 3.1 公共骨架（所有 kind 一致）

```
<kind> <cycle> <inst_nr> <pc> <inst_hex> <body:26> <note>
  0      2        13        24     33         42       68     ← 各列起点（0-based）
```

| 字段 | 格式 | 说明 |
|---|---|---|
| `kind` | 1 字符（第 0 列） | `I` `M` `D` `E` `F`（`S` 保留不用） |
| `cycle` | `%010` + PRIu64（第 2 列） | 仿真周期（口径 = `statistic.cycle_nr`） |
| `inst_nr` | `%010` + PRIu64（第 13 列） | 第几条**退休**指令（口径 = `statistic.inst_nr`） |
| `pc` | `%08x` 小写（第 24 列） | 无快照时用 `--------` 占位保列宽 |
| `inst_hex` | `%08x` 小写（第 33 列） | 机器指令 |
| `body` | 自由文本，**右侧补空格到 26 列**（42..67） | 见 §3.2 |
| `note` | 从第 **68** 列开始 | 附加信息（写回值、访存、`skip_ref`、trap 等） |

硬约束：**一行一条、无换行、无制表符、无 ANSI 颜色码、行尾无空格**；定长定列，便于 `awk`/`sort`/`diff`；超过条目容量（160 B）在尾部用 `~` 标记截断。

> **排版口径（v0.5 起；列起点由 `include/core/Trace.hpp` 的 `kCol*` 常量单点定义）**
> 1. **前 5 列本来就定宽**（`kind` 1 + 空格 + `%010` + 空格 + `%010` + 空格 + `%08x` + 空格 + `%08x`），
>    所以列名行与记录行**逐字符对齐**：`#` 落在 kind 列（列名行本身是注释），
>    `cycle/inst_nr/pc/inst/body/note` 各落在 2/13/24/33/42/68 列。
> 2. **第 6 列 `body` 定宽 26 列**（右侧补空格），因此第 7 列 `note` 从固定第 68 列起 ——
>    `awk '{print substr($0,69)}'` 一次拿到所有 kind 的 note，`M` 的 `R M[…]`、`D` 的 `W data=…`、
>    `I` 的 `; rd<=…` 不再各排各的。组装只有一处实现：`trace_body_note()`（§8 第 1 项）。
> 3. **两个退化情形不补空格**（否则会引入前导/行尾空格，违反上面的硬约束）：
>    `body` 为空 → 只写 note；`note` 为空 → 只写 body。`body` 超 26 列时不截断（内容撑开这一列，
>    后续列逐行右移一位）—— 信息比"整齐"重要。
> 4. `I` 行的 note 自带 `; ` 前缀（沿用迁移前 ITRACE 的写法），所以它的**值**在第 70 列；
>    `M`/`D` 行的 note 直接在第 68 列。列名行里的 `note` 对准的是**首字符**。

> **T2 订正（列口径的两条细则）**
> 1. **`inst_nr` 的"当下"**：`I` 行取 `statistic.inst_nr`（该指令**已**退休）；`M`/`D` 行取 `statistic.inst_nr + 1`
>    —— 访存/设备访问发生在**该指令退休之前**（store 的总线握手更早，见 `device/serial.cpp` 的注释），
>    +1 之后同一条指令的 `I` 行与 `M` 行的 `inst_nr` 才对得上。`E` 行取当前值（事件不归属某条在飞指令）。
> 2. **取不到快照时用 0**：`E` 行在极早期（复位窗口内）可能拿不到有效 pc/inst，此时两列是 `00000000`；列宽仍然对齐。

### 3.2 各 kind 的记录行

**I（指令）**

```
I 0000000001 0000000001 8000000c 038000ef jal 0x38                  ; ra<=0x80000010
I 0000000005 0000000002 80000044 ff410113 addi sp, sp, -0xc         ; sp<=0x80008ff4
I 0000000009 0000000003 80000048 00000517 auipc a0, 0               ; a0<=0x80000048
I 000212511 000053110 800000ec 00000073 ecall                       ; trap cause=11 mepc=800000ec
```
（前三条是 npc 跑 dummy 的**实测**行 —— body 补到 26 列后 `;` 都在第 68 列。）

- `body` = 反汇编（capstone；RV32E 寄存器名表已在 `Simulator.cpp:72-84`）；mnemonic 与操作数用单空格规整，不照抄 capstone 的列对齐，保证列宽可预测。
- **补 3 项**：① `; rd<=value`（写回值，`rd==x0` 或未写回则省略）——定位"算错"的第一手信息；② `; trap cause=..mepc=..` / `; mret`（等 CSR/中断接入，之前先归入 `E`）；③ 只在写 CSR 时附注 `; csr<name><-value`，避免刷屏。
- **不记录"没退休的空拍"**：CPI≈4，会带来 3/4 的噪声；确有需要再给 `TRACE_BUBBLE=1`。
- 分支方向由 `pc` 变化隐含，不单列 `taken`。

**M（访存）**

```
M 0000000017 0000000005 80000050 00112423 sw ra, 8(sp)              W M[80008ffc]<-80000010 len=4 mask=0xf
M 0000000129 0000000028 80000064 00064303 lbu t1, 0(a2)             R M[800005a8]->6c6c6548 len=1 mask=0x1
M 000212520 000053111 800000f4 00032303 lw t1, 0(t1)               R M[80009000]->00000061 len=4 mask=0xf mode=DBG
```
（前两条是 dummy 的实测行；第三条是 `mode=DBG` 的示意 —— 三条的 note 都在第 68 列。）

- 方向用 `R`/`W`（比 `>>`/`<<` 醒目且好 `awk`）；`M[addr]->data` / `M[addr]<-data` 也带 `len`（1/2/4，由 mask 推出）与 `mask`（npc 的 DPI 天然带 `wmask`）。
- **`mode=DUT|DBG`**：区分 RTL 真实访存与调试器/表达式求值触发的读（sdb 的 `x`/`p`），默认 `DUT`，只有 sdb 路径标 `DBG`。**这条必须一开始就设计**，否则调试器自己的读会把 trace 污染得一塌糊涂。
- 可选：命中 `pmem`/`mrom`/`flash` 时附区域名（走设备表）。

> **T2 订正（M 行的落地口径）**
> * `len`/`mask` 的来源：**读**由当拍 `instruction` 的 funct3 推出（`lb/lbu=1`、`lh/lhu=2`、`lw=4`），
>   `mask = ((1<<len)-1) << (addr&3)`；**写**直接用 RTL 给的 `wstrb`（npc 是 4 位 strobe），
>   `len = popcount(mask)` —— 半字/字节写在这里不会丢信息。
> * 读的 `data` 是 **RAM 返回的整个字**（不是符号扩展后的 load 结果）：按字节/半字 load 的取值由 RTL 的 LSU 自己切，
>   trace 只如实记总线上的数据；`len`/`mask` 两列告诉你怎么解读它。
> * `mode=DBG` 的行来自**宿主侧**的 `vaddr_read/vaddr_write`（sdb 的 `x`/`p`、表达式里的 `*addr`），
>   它们不经过 DPI，所以 pc/inst 取宿主快照、`inst_nr` 也是当前值（调试时 CPU 停着）。
> * 归属指令"看起来不对"时（读的归属指令 opcode 不是 LOAD / 写的不是 STORE），行尾会多一个 `; op=0xNN`
>   —— 实测为 0 次（§3.3），留着是为了将来 RTL 时序一变就能**在 trace 里**立刻看出来，而不是静默记错。

**D（设备）**

```
D 0000001611 0000000365 8000003c 00a2a023 Dev#0 uart@10000000       W data=0x00000048 mask=0xffffffff byte='H' ; skip_ref
D 000212600 000053200 800000a8 0000a303 Dev#1 clint@10000048        R +0x00 -> 0x0001c2f3 ; mtime lo
```
（第一条是 dummy 的实测行：`Dev#0 uart@10000000` 补到 26 列后 `W data=…` 在第 68 列；第二条示意。）

- `Dev#<idx> <name>@<base>` + 方向 + 字段；idx/name/base 全部来自设备表（§6），不在代码里硬编码。
- 附注：`; skip_ref`（该访问触发了 `difftest_skip_ref()`）；`byte='a'` 这类"人类可读"解码只给最常用的设备加，不做通用寄存器解码。

> **T3 订正（D 行的落地口径）**
> * **不带 body（反汇编）列**：D 行的信息量在"哪个设备 + 方向 + 数据 + `skip_ref`"，归属指令由 pc/inst 两列给出；
>   省一次 capstone 调用（M/D 高频时这是白花钱）。实测形态：
>   `D 0000001611 0000000365 8000003c 00a2a023 Dev#0 uart@10000000 W data=0x00000048 mask=0x000000ff byte='H' ; skip_ref`
> * **`mask` 是 32 位**：npc 的 UART 把 `Wstrb` **按字节展开**成 32 位掩码（`UART.sv:14-21`：
>   `{8{wstrb[3]},8{wstrb[2]},8{wstrb[1]},8{wstrb[0]}}`），与 `npc_pmem_write` 的 4 位 strobe **不同口径**；
>   `len` 数的是"哪些字节通道被使能"。所以 D 行打 32 位原值，M 行打 4 位值 —— 不是笔误。
> * **pc/inst 取宿主快照**（不是活信号）：设备写口在 `src/device/serial.cpp`（另一个 TU），拿不到平台侧的活信号通道。
>   §3.3 的 T0 实测：快照与活信号只在**复位窗口的前 4 次取指**不同，对 D 行没有影响。
> * npc 的 D 行目前只有 **UART 写**一条来源；UART 读（`UART.sv` 里 `Rdata='0'`）与 CLINT 的 `mtime` 读都在 RTL 内完成，
>   宿主看不见（`docs/Trace_design.md` §0 的现状表就是这个问题）。SoC 侧设备全在 RTL 内 → 待 T5 的 tap。

**E（事件，新增）**

```
E 000212600 000053200 8000012c 00000000 watchdog: no retire for 200000 cycles
E 000212590 000053199 8000012c 00000000 difftest MISMATCH sp: ref=0x00000000 dut=0x80009000
E 000212580 000053198 80000130 00000033 watchpoint #1 hit at 0x80000130 (x10=0x00000000)
E 000212570 000053197 80000134 00000073 BAD TRAP pc=0x80000134 cause=11
```

- 事件行也填 `cycle/inst/pc/inst`（取当拍快照，保持列对齐）；完全无快照才用占位。
- 写进**同一个环**的理由：现在这些信息只打 stdout，崩溃后**没法与指令流对齐**；合进同一环后"最后 N 条"同时含指令、访存与事件，这是本设计最大的收益。
- 数据来源点：`src/cpu/dut.cpp`（`isa_difftest_checkregs` 的 mismatch）、`src/monitor/watchdog.cpp:30-48`、`src/monitor/sdb/watchpoint.cpp`、`Simulator.cpp` 的致命 trap 钩子。

> **T2 订正（E 行的落地口径与来源点）**
> 全部经 `trace_event(cpu, pc, inst, fmt, ...)` 记（实现在 `src/core/trace.cpp`，格式化进 160 B 条目）：
>
> | 事件 | 触发点（真实文件:行） | 实测行 |
> |---|---|---|
> | 看门狗 | `src/monitor/watchdog.cpp` 命中阈值、调 `print_watchdog_state()` **之前** | `E 0000000500 0000000112 800000a4 00060793 watchdog: cycle budget CYCLES=500 exceeded` |
> | 监视点 | `src/monitor/sdb/watchpoint.cpp` 的 `wp_scan_wp()` 里值变化分支 | `E 0000000001 0000000001 80000044 038000ef watchpoint #0 $pc = 0x80000044` |
> | BAD TRAP | `src/monitor/monitor.cpp` 的 `print_trap_state(state != 0)`（**含**致命 trap 与 `ebreak` 非零退出码两条路径） | `E 0000000151 0000000038 800000a4 00100073 BAD TRAP exit code=1` |
> | 致命 MMIO | `src/device/serial.cpp` 的未知地址分支 | `MMIO write to unknown address 0x…` |
> | difftest 失配 | `src/cpu/dut.cpp` 的 `isa_difftest_checkregs()`（寄存器失配 / PC 失配各一条） | 未触发（见下） |
>
> * **BAD TRAP 路径同时补了 dump**：`print_trap_state()` 在 `state != 0` 时记 E 行 + 调 `report_diagnostics()`
>   → "崩溃现场"从此不再只有看门狗才有（这是一次**有意的输出变化**，见 §11 的基线重冻）。
> * **difftest 失配的 E 行未做端到端实测**：构造真实失配需要一个"行为确实不同"的参考实现。
>   试过两条路都被参考实现自身的限制挡住：让 DUT 读 UART（`0x10000000`）→ 参考在越界地址上 panic；
>   读 `mcycle` → 参考报 `unsupported csr addr`，随即在它自己的 `check_reg_idx` 上 assert 挂掉。
>   该分支与上面几条**共用同一个 `trace_event()`**（只差格式化字符串），风险在"不被触发"而不是"记错"。
> * `ebreak`/致命 trap 的 pc/inst 需要**现采一次活信号**（`Simlator::sample_now()`）：这两个钩子是在 RTL 的
>   **译码组合逻辑**里被调用的，宿主"每拍快照"这时还停在上一条指令（实测未加 `sample_now()` 时 inst 列差一条）。

**F（函数，延后）**

```
F 000212500 000053190 800000a0 00000000 call  main+0x10  depth=2
F 000212560 000053196 800000d4 00008067 ret   main+0x44  depth=1 ->0x80000044
```

**S（系统调用）**：v1 不定义。将来若接 NEMU/OS：`S ... syscall <name> args=[..] ret=..`，payload 语义由被 trace 的 OS 定义。

### 3.3 数据来源与"指令相关性"（必须先做实验）

- `I` 行最干净：`on_commit` 时刻的 `before` 快照就是这条指令本身。
- `M`/`D` 行有**风险**：DPI/总线事件发生在"指令还在流水线里"的时刻，不等于它退休的时刻。
  - npc：写 UART 的握手发生在 store **退休之前**（`device/serial.cpp:33` 的注释就是靠 `difftest_skip_ref()` 兜住这个时间差）；`LSU.sv:100-121` 的 AR/AW/W 在总线握手拍发出。
  - SoC：DRAM 读写经过 SDRAM 控制器，返回更晚（几十拍）。
- 三种取数方案：

| 方案 | 做法 | 精度 | 成本 |
|---|---|---|---|
| ① 在飞快照 | 直接用事件时刻的 PC/inst | 可能差 1 条（store 尤其明显） | 零成本，先做 |
| ② RTL 打标签 | 给 LSU 的访存请求附带 PC/inst（`public_flat_rd` 是既有通道） | 精确 | 改 RTL（只读 tap），两平台通用 |
| ③ 宿主配对 | 事件入 FIFO，等到对应指令退休拍再配对输出 | 精确 | 复杂，需要记录"在飞窗口" |

- **推荐**：v1 用 ①，并在 DPI 里同时打印 `snap_commit.pc` 与 `DUT_CPU_SIG(rootp,"PC_current")` 做一次对照实验（T0），把偏差量出来写回本文档；偏差若影响可用性，再上 ②。
- 语义上限说清楚：trace 里的 `cycle/inst_nr/pc/inst` 只表示"**该事件的归属指令**"，不承诺"总线握手与退休同拍"。

### 3.3.1 T0 实测结论（2026-10-01，npc 平台）

方法：在 `npc_pmem_read/write`（DPI 外壳）里临时插桩，收集 (读地址, 当拍活信号 `PC_current`/`instruction`)，
再用 `ITRACE=1` 的日志按**退休指令**做交叉验证（逐 pc 直方图比对）。跑 dummy（555 inst / 2485 cycles）与 prime（53108 inst / 212509 cycles）。

| 观测 | dummy | prime | 说明 |
|---|---|---|---|
| 总读次数 | 625 | 53136 | 每次取指 1 次 + 每次 load 1 次 |
| 取指读（`读地址 == 当拍 PC_current`） | 559 | 53112 | ≈ 退休指令数（555 / 53108）+ 取指重发 |
| 数据读（`读地址 != 当拍 PC_current`） | **66** | **24** | 与退休的 `load` 条数**完全相等**（66 / 24） |
| 数据读的逐 pc 直方图 vs 退休 load 的逐 pc 直方图 | **逐 pc 完全一致** | **逐 pc 完全一致** | 无漏记、无重复计数 |
| 写次数（`npc_pmem_write`） | 41 | 15 | dummy 另有 26 条 store 写 UART（不经 RAM DPI）→ 41+26 = 67 = 退休 `store` 数 |
| 归属指令 opcode 校验 | 66/66 是 LOAD | 24/24 是 LOAD | 写侧 41/41、15/15 是 STORE |
| 意外标记 `; op=0xNN`（§3.2） | 0 | 0 | 判据没有出现"看起来不对"的归属 |
| 宿主快照 `snap` != 活信号 | 4 / 625 | 4 / 53136 | **全部是复位窗口里的前 4 次取指**（`snap.pc` 还是复位前的 0，活信号已是 `0x80000000…c`）；数据访问一处都没有 |

**结论（写回 §3.3）**：

1. 判据 **①（在飞快照）在 npc 上足够精确**：用"读地址 == 当拍 `PC_current`"把取指读挑掉之后，
   剩下的读与退休 load **1:1 完全对上**（逐 pc 直方图逐项相等），不需要上方案 ②/③。
   这条判据成立的依据是 RTL 事实：IFU 的取指地址就是 `PC_current`（`npc/vsrc/core/IFU.sv:55`）。
2. **不能**用"当拍 `instruction` 的 opcode == LOAD"来判数据读：取指成交时 `instruction` 往往还是**上一条** load
   （dummy 559 次取指读里恰好有 66 次、prime 53112 次里有 24 次），会把每条 load 记两遍 —— 这正是 §14.1 担心的
   "差 1 条"，偏移方向是"取指读到的是上一条指令"。实测把这条路彻底否掉了。
3. `M` 行的 pc/inst 因此取 **DPI 时刻的活信号**（平台适配器直接读层次化信号），不是宿主快照；
   `D` 行取宿主快照（跨 TU 拿不到活信号），两者差异只出现在复位窗口的取指上（对 M/D 无影响）。

### 3.4 过滤与门控（v1 就有）

过滤器在**格式化之前**判定（性能与噪声一起解决）：

| 参数 | 默认 | 作用 |
|---|---|---|
| `TRACE_KINDS=IMDE` | 编译进来的全部 kind | 只记录指定类别 |
| `TRACE_FROM_CYCLE=<n>` | 0 | 从第 n 个周期开始记（下界，**含**） |
| `TRACE_TO_CYCLE=<n>` | 无上界 | 记到第 n 个周期为止（上界，**含**） |
| `TRACE_FROM_INST=<n>` | 0 | 从第 n 条退休指令开始记（下界，含） |
| `TRACE_TO_INST=<n>` | 无上界 | 记到第 n 条退休指令为止（上界，含） |
| `TRACE_PC=<lo>-<hi>` | 全空间 | 只记 pc 落在区间的记录 |
| `TRACE_ADDR=<lo>-<hi>` | 全空间 | 只记地址落在区间的 M/D 行 |

`cycle`/`inst_nr` 是**闭区间窗口** `[from, to]`：只给 `from` = "从第 n 拍起"，只给 `to` = "到第 n 拍为止"，
两个都给 = 只记这一小段 —— 跑几十万条指令时，这比"环里最后 N 条"更可控（也是"别一股脑全打印"的正解）。
两端是分开解析的（`KEY=value` 先后顺序无意义），所以在 `Config::parse()` 收尾处一次性校验：
`from > to` 直接 `ERROR: …` + usage + `exit(1)`，不静默跑出一份空环。

理由：环只有 N 条，跑几十万条指令时"最后 N 条"常常正好是你想要的；配合 PC 过滤能把噪声压掉 100×，也让昂贵的反汇编只在命中时发生。

> **T3 落地**：七个过滤参数全部实现（`Config::TraceConfig` → `Tracer::configure()` → `Tracer::wanted()/wanted_mem()`），
> 判定点确实在格式化之前（`itrace.cpp` 里 `logbuf` 写完之后、`trace_format_body()` 之前；
> `mtrace.cpp`/`dtrace.cpp` 里 `begin()` 不通过就直接返回，capstone 一次都不调）。实测见 §11 的 T3 表。
>
> **注意两点**：
> 1. 环文件是**定长**的（§4.1：448 B + N×192 B），所以 `TRACE_KINDS=MD` 的"变小"体现在 **`count` 与内容**，
>    不体现在文件大小（始终 197056 B）。
> 2. `TRACE_ADDR` 只作用于 `M`/`D` 行（其它 kind 没有访存地址）；`TRACE_PC` 作用于所有 kind 的"归属指令 pc"。

### 3.5 与现有 stdout 行为的关系（对拍红线）

| 场景 | 现状 | 迁移后 |
|---|---|---|
| `ITRACE=1` 逐条打印 | 打，且是 S4 基线的一部分（`itrace.log` 1431 行） | **默认不打**（v0.5 起）：trace 只落盘，stdout 干净。要那串逐字节历史回显就 `TRACE_STDOUT=1` —— 此时由 `Tracer::emit()` 打 `Record::echo`（同一时间点、同一格式、逐字节不变） |
| `ITRACE=1` 的 `on_report` 环 dump | 打 16 条（`InstTracer::print_irring()` + 青色头尾行） | **旧实现整体删除**（决策 #11）：改由 `Tracer::dump()` 输出统一格式的最近 N 条（首行后带列名行，§4.4）→ 这是一次**有意的基线变更**，T1 收尾时一次性重冻 |
| `MTRACE/DTRACE=1` | 无输出 | 默认**只落盘**、不刷屏；`TRACE_STDOUT=1` 才逐条打 |
| 默认（无 trace 开关） | — | **零新增 stdout 行、零新增文件** |
| 新增配置回显行 | — | 只在显式给出 `TRACE_*` 参数时打印一行摘要 |

> **T2/T3 落地 + v0.5 口径变更**：上表逐条实现。补充三条实测口径：
> 1. **`TRACE_STDOUT=1` 与程序自身的 stdout 会交错**：UART 写进来的字符是程序输出（`putchar`），
>    紧随其后的 trace 行会接在同一行上（实测 dummy：写入环 107 条 M 行，stdout 里只有 82 行是"行首"）。
>    要数记录条数就看**环文件/banner 里的 `count`**，不要数 stdout 的行。
> 2. **`TRACE_STDOUT` 管住全部回显**（v0.5）——包括 `ITRACE=1` 的历史回显：默认 `0` 时**一条都不打**
>    （dummy 实测：`build/npc-itrace` stdout 65 行、trace 行 **0** 行；`build/npc-noperf-itrace-mtrace-dtrace`
>    stdout 17 行、trace 行 **0** 行）；`1` 时**每条记录都回显**、一条不多一条不少：
>    `npc-itrace` 1426 行 = 65 行基础 + 1 行配置摘要（`[trace] kinds=IE ring=1024 file=… stdout=1 dump=0`）+ 1360 条记录，
>    `npc-noperf-itrace-mtrace-dtrace` 1739 行 = 17 + 1 + 1721 条（I=1360、M+D=361，与环文件 `count=1721` 一致）。
>    I 行打 `Record::echo` —— 逐字节等于迁移前的 ITRACE 行（含 ANSI 与换行，
>    形如 `\x1b[1;34m[cycle=1] [inst_nr=1] [PC=0x8000000c] inst: 038000ef jal\t0x38\n\x1b[0m`）——
>    实测 1360 行 `[cycle=` 与迁移前基线**逐字节相同**（§11 v0.5 证据）；
>    没有 echo 的 M/D/E/F 打环内那行文本（stdout 上它前面会带一个 `\x1b[0m` 颜色复位）——
>    同一拍只出现一次，不会双份。
>    因此 **`refactor-history.md` §9.3 那条"ITRACE=1 逐条回显逐字节对拍"现在要带 `TRACE_STDOUT=1` 跑**（见 §11）。
> 3. **`TRACE_*` 是程序参数、不是环境变量**（`TRACE_FILE` 例外，两种写法都行）：`TRACE_STDOUT=1 ./sim --batch x.bin`
>    会**静默无效**（`Config::parse` 只从 `KEY=value` 位置参数里收），要写成 `./sim TRACE_STDOUT=1 --batch x.bin`
>    （按仓库惯例，参数排在镜像路径之前）。实测踩到过，记在 §11 的 v0.5 小节。
> 4. **"回显"与"落盘"是两件事**：`TRACE_STDOUT=0` 不影响环文件内容（I 行的 `echo` 缓冲照旧填，
>    sdb 的监视点展示要用它），只是不往 stdout 写。

## 4. 环形缓冲与落盘（mmap 环形文件）

### 4.1 文件布局（**纯文本**：三行头 + 定宽行）

```
offset 0    : header（448 B）= 注释行 192 B + 计数行 64 B + 列名行 192 B
offset 448  : entry[0] ... entry[N-1]（每条 192 B = 191 字符 + '\n'）
```

文件里**没有一个二进制字段、也没有一个 NUL 字节** —— 它就是一份普通的定宽文本日志：编辑器里直接翻、
`grep`/`awk`/`sort`/`wc -l` 都能用，**不需要任何专用脚本**。文件长这样（npc 跑 dummy 实测 `head -5`；
`build/npc-noperf-itrace-mtrace-dtrace` + `TRACE_FROM_INST=1 TRACE_TO_INST=200`，取窗口是为了让 `count` 小于环容量、
下面两条就是**最早**的两条记录；文件里列名行是补空格到 191 字符的，这里按剪裁后的样子显示）：

```
#SIMTRACE v2 ring=1024 kinds=IMDE isa=riscv32e plat=npc build=Oct  3 2026 18:49:22 prog=dummy args=ring=1024
count=00000000000000000243 next=00000000000000000243
# cycle      inst_nr    pc       inst     body                      note
I 0000000001 0000000001 8000000c 038000ef jal 0x38                  ; ra<=0x80000010
I 0000000005 0000000002 80000044 ff410113 addi sp, sp, -0xc         ; sp<=0x80008ff4
```

```c
/* 头部三行也是文本：字段名可 grep，定宽十进制便于正则/排序 */
char head[192];    /* "#SIMTRACE v2 ring=… kinds=… isa=… plat=… build=… prog=… args=…" + 空格填充 + '\n' */
char stats[64];    /* "count=000…555 next=000…555" + 空格填充 + '\n'（先写记录、后写它） */
char cols[192];    /* 列名行：与记录行的列逐字符对齐（§3.1），'#' 落在 kind 列 → 自身仍是注释 */

/* 每条记录 = 一整行：191 字符（不足用**空格**补齐）+ '\n' */
char line[192];
```

- 尺寸：1024 × 192 B + 448 B = **197056 B**（≈192 KB）；`TRACE_RING` 可调（编译期）。
- **列名行**（v0.5 新增，第 3 行）：`head -3` 就能回答"每一列是什么"，不用翻文档；`grep -c '^I '` 之类的
  脚本不受影响（它自己是 `#` 开头的注释行）。**文件头与 `dump()` 用同一个函数生成**（`format_cols_line()`），
  不会两处走样；列宽改了它自动跟（§3.1 的 `kCol*` 常量）。
- **为什么不留结构化二进制字段**（v1 曾把 `kind/pc/inst/len/cycle/inst_nr` 堆在每槽前 32 B，见 §10 决策 #12 的订正）：
  那等于交出一个**只能靠专用脚本读**的文件 —— `cat` 时数字段与 NUL 填充混进可读行之间（非法 UTF-8 显示成乱码）、
  `grep` 会把它判成 binary、编辑器里根本看不了，**直接违反本文档 §1 第 1 条**。而 `kind`/`cycle`/`inst_nr`/`pc`/`inst`
  本来就在每行的**定宽文本列**里（`I ` + cycle(10) + inst_nr(10) + pc(8) + inst(8) + body），二进制那份是纯冗余。
- **定宽 + 空格填充**是"环能 O(1) 定位第 i 槽"的前提；空格在编辑器/grep 里不可见，列位置仍然固定，
  所以 `grep -c '^I '`、`awk '{print $2}'`、`sort -n -k2` 都照常可用。
- 每行末尾的 '\n' 是**最后**写的一个字节 → 任何时刻（含被 `kill -9` 撕在半路）槽里都是一行完整文本，
  不会出现"半行 + 旧尾巴"。
- 顺序：环装满之前物理顺序 = 时间顺序；**环满之后**文件是从最旧一条起算的一圈（`count`/`next` 记着写到哪了）。
  要时间序就 `sort -n -k2 <file> | tail`（第 2 列是 cycle），或者用程序自己的 dump（已按时间序）。
- 未用到的槽是**空行**（191 空格 + '\n'）：`wc -l` 恒为 `N + 3`，`行数 - 3 - 记录数 = 空闲槽数`。
- 计数行是定宽 20 位十进制：覆盖写不会"越写越短"，`grep -o 'count=[0-9]*'` 即可拿总条数。
- 每次 run 覆盖整份文件（头三行 + 全部槽），所以文件里只有本次 run 的记录。
- 顺序保证：**先写记录行、再更新计数行**；崩溃最多丢"正在写的那一条"，不会把半行当有效数据。
  （相比 v1 的"两次 8 字节对齐写"，计数行现在是 53 B 文本、理论上可被撕 → 条目本身不受影响，
  计数行读不出时按"数所有以 `I/M/D/E ` 开头的行"兜底。）


### 4.2 为什么是 mmap（崩溃安全）

- 文件以 `MAP_SHARED` 映射，写入即写内存；进程被 `SIGSEGV`/`abort()`/`kill` 杀掉时**内核对脏页照常回写 → 不需要任何 atexit/信号钩子**。这是选它而不是"内存环 + 崩溃时 dump"的决定性理由。
- 首次 `emit` 才创建文件（`open` + `ftruncate` + `mmap`）；一个 kind 都没开 → 不创建（默认跑法零副作用）。
- 不需要 `msync`/`fsync`；正常退出 `munmap`/`close` 即可。`atexit` 只用于"要不要把环 dump 到 stdout"。

### 4.3 命名与路径

- 目录：**程序所在目录** = `$(BUILD_DIR)`。做法：`Makefile` 注入 `-DSIM_BIN_DIR="$(BUILD_DIR)"`（编译期确定，无运行期猜测）；运行期 `TRACE_FILE=<path>` 可覆盖；`/proc/self/exe` 求目录作兜底。
- 文件名：`<isa>-<platform>-<prog>.trace`
  - `<isa>` / `<platform>` = 编译期宏 `ISA` / `PLATFORM`（`Makefile:85` 已注入）；
  - `<prog>` = 镜像名去扩展名，**并去掉结尾的 `-<isa>-<platform>`**（否则会得到 `riscv32e-npc-dummy-riscv32e-npc.trace`）；无镜像时用 `builtin`；
  - 例：`riscv32e-npc-dummy.trace`、`riscv32e-soc-prime.trace`。
- 对照：现有 `VCD_FILE` / `PERF_FILE`（`Makefile:96-99`）落在 CWD。本设计**不改**它们的路径（会动脚本/基线），只把 trace 按要求落 build 目录；统一产物目录列为后续可选事项。

### 4.4 dump 与"运行时打印"

- 崩溃/诊断路径（`report_diagnostics()`）→ 把环按时间序打到 stdout，首尾各一行说明（`---- trace (last N) ----` / `---- end of trace ----`）。
  首行说明之后的**第 1 行是列名行**（同一个 `format_cols_line()` 生成，与文件头第 3 行逐字节同源）—— 崩溃现场只有
  一份 stdout 日志时，也能看懂每列是什么。
- 正常结束：默认**不再 dump 到 stdout**（避免把 MTRACE 的 stdout 变成长篇，也保住 T1 的逐字节基线）；要 dump 就 `TRACE_DUMP=1`。
- `TRACE_STDOUT=1`：逐条刷屏（性能与对拍后果自担），只用于交互式调试；`ITRACE=1` 的历史回显也归它管（默认 `0` = 一条不打，§3.5）。
- 文件里**永远是无颜色码的纯文本**；stdout 可加颜色。v0.4 起文件本身也是**能直接看**的定宽文本
  （无二进制字段、无 NUL、无 ANSI），`cat`/编辑器/`grep` 都行（§4.1）。

> **T2/T3 落地（dump 的时机与次数）**
> * **一段环只 dump 一次**（`Tracer::dump()` 里有 `dumped_` 判据）：看门狗路径会先经 `perf_report()`（可能因
>   `TRACE_DUMP=1` 先 dump）再调 `report_diagnostics()`，重复打印同一段"最后 N 条"没有任何信息增益。
> * dump 的入口有三处：看门狗报告（`print_watchdog_state` → `report_diagnostics`）、
>   **BAD TRAP**（T2 新加：`print_trap_state(state != 0)` → `report_diagnostics`）、
>   正常结束（`TRACE_DUMP=1` → `report_trace_at_exit`）。
> * 事件行是**最后写进环的**，所以它在 dump 里就是最后一行 —— 实测看门狗：
>   `---- trace (last 113) ----` 的末行是 `E 0000000500 … watchdog: cycle budget CYCLES=500 exceeded`
>   （T1 时同一场景是 `last 112`、末行是一条 `I`）。

## 5. WaveTrace：崩溃前一段波形

Verilator 不能"回溯"，但有成熟替代：

| 方案 | 做法 | 评价 |
|---|---|---|
| 滚动分片（推荐） | `WAVE_SLICE=<n>` 每 n 拍 `tfp->openNext(true)`；只保留最近 `WAVE_KEEP=<k>` 片（删最旧） | 每片自带 `fullDump(true)` 完整初值，可独立打开；崩溃时"最后一段"= 最后一片 |
| 按字节 rollover | `rolloverSize(bytes)` | 最省事，但"崩溃前覆盖多少周期"不确定 |
| 脚本重跑 | 崩溃时打印崩溃周期 T，用 `CYCLES=T±window` 重跑只 dump 窗口 | 零常驻磁盘成本，适合 CI（npc 确定性，同镜像必然复现） |

- 分片名沿用 Verilator 自动后缀：`<prog>_cat0000.vcd`、`_cat0001.vcd`…（`verilated_vcd_c.cpp:135-190`）。
- 约束：分片只作用于波形；**日志环与它无关**（环一直保留最后 N 条记录，不需要波形也在场）。`--autoflush` 已开（`Makefile:129-131`）→ SIGSEGV 时当前片尾部不丢。
- 默认 `WAVE_SLICE=0`（关闭分片 = 现状单文件），保证默认路径零变化。

> **T4 落地（命名与实现位置）**
> * 命名能从"第一片"就整齐：Verilator 的 `openNext(true)` 只在**当前文件名的末尾已经带 `_catNNNN`** 时才递增序号
>   （`openNextImp`），所以适配器先把 `VCD=` 的路径改成 `<stem>_cat0000.vcd` 再 `open()` —— 否则第一片会叫 `<stem>.vcd`、
>   后面才叫 `_catNNNN`（混乱）。删除旧片也用同一套命名规则拼回去（`<stem>_cat%04d.vcd`）。
> * 实现位置：**平台适配器**（`src/platform/{npc,SoC}.cpp` 各一份 `wave_slice_step()`，每拍一次判空/换片）。
>   与 §8 第 8 行写的"放 `src/Simulator.cpp` 的 `update_wave()`"不同：Verilator 的 VCD 类型与命名规则只允许出现在适配器
>   （红线 1），引擎侧只传 `WAVE_SLICE`/`WAVE_KEEP` 两个数进去。
> * 实测（dummy，`WAVE_SLICE=100 WAVE_KEEP=3`）：跑完只留下 `_cat0023/_cat0024/_cat0025.vcd` 三片，
>   时间区间首尾相接（`#4600-4799`、`#4800-4999`、`#5000-5031`），三片都能被 `vcd2fst` 严格解析（→ GTKWave 可打开）。
> * 片数上限 10000：Verilator 的序号是 4 位十进制，超过会回绕（`9999` → `0000`），代码里不做额外处理。

## 6. 设备表（DeviceMap）

```c
/* name, base, size, kind */
{ "clint", 0x10000000, 0x10000,   DEV_MMIO },   /* 含 mtime/mtimecmp */
{ "uart",  0x10000000, 0x1000,    DEV_MMIO },
{ "mrom",  0x20000000, 0x1000,    DEV_ROM  },
{ "flash", 0x30000000, 0x2000000, DEV_ROM  },
{ "pmem",  0x80000000, 0x8000000, DEV_RAM  },
```

地址依据：npc UART `src/device/serial.cpp:7-9` 与 AM `abstract-machine/am/src/riscv/npc/trm.c:16`；CLINT `npc/vsrc/core/ClintXbar.sv:11-12`；SoC MROM/FLASH `src/platform/SoC.cpp:29-35`；pmem `src/memory/pmem.cpp:11-16`。

> **T3 订正（落地表与 §6 草案的两处差异，实现在 `src/device/devicemap.cpp`）**
> 1. **clint 的基址是 `0x10000048`（`mtime`），不是 `0x10000000`**：RTL 里 `ClintXbar.sv:11`
>    （`CLINT_BASE = 32'h1000_0048`）、`Timer.sv:8,55-57`（`mtime` / `mtimecmp`）。草案把 clint 也写在 `0x10000000`，
>    会与 uart 窗口**重叠**（查表只能命中一个）。现在两段区间不重叠：uart 取 RTL 解码窗口
>    （`Xbar.sv:20` 只放行 `[UART_BASE, UART_BASE+4]`，表里按 8 B 记），clint 从 `0x10000048` 起 4 KB。
> 2. **flash 的大小取 `SoC.cpp` 的 `FLASH_SIZE`（`0x10000000`）**，不是草案里的 `0x2000000` ——
>    以代码（宿主侧实际的镜像缓冲区）为准。
> 3. `Dev#<idx>` = **表行号**（本实现的顺序是 `uart=0, clint=1, mrom=2, flash=3, pmem=4`）；
>    §3.2 的 D 行示例按此写成 `Dev#0 uart` / `Dev#1 clint`（v0.5 统一）；`Dev#N` 在进程生命周期内稳定，
>    但脚本**按名字匹配更稳**（表顺序属实现细节）。
> 4. 查表函数 `device_lookup()` 取**首个命中**（区间已保证不重叠）；`dev_kind_name()` 给 `MMIO/RAM/ROM`。

- 三个用途：① DTRACE 的 `Dev#idx name@base`；② MTRACE 附区域名（顺带区分"设备访存"与"内存访存"）；③ 将来"MMIO 访问自动 `skip_ref`"的判定依据（现在 skip 由 RTL 显式调用 `Timer.sv` / `UART.sv`，不急着改）。
- 归属：接口 `include/core/DeviceMap.hpp`（core 契约层，difftest/trace 都能用），实现 `src/device/devicemap.cpp`（与设备层同目录）。

## 7. 开关与参数总表

**编译期**（`include/simconfig.h` + `Makefile`，进 `BUILD_VARIANT` 目录名）：

| 宏 | 默认 | 说明 |
|---|---|---|
| `SIM_ITRACE` | 0 | 已有；I trace |
| `SIM_MTRACE` | 0 | 已有；M trace |
| `SIM_DTRACE` | 0 | 已有；D trace |
| `SIM_FTRACE` | 0 | 已有；F trace（延后实现） |
| `TRACE_RING` | 1024 | **新增**；环容量（条） |
| `SIM_BIN_DIR` | Makefile 注入 | **新增**；产物目录 = `$(BUILD_DIR)` |

**运行期**（`Config`，`KEY=value` 风格；默认不改 stdout）：

| 参数 | 默认 | 说明 |
|---|---|---|
| `TRACE_FILE=<path>` | `$(SIM_BIN_DIR)/<isa>-<platform>-<prog>.trace` | 覆盖落盘路径 |
| `TRACE_KINDS=IMDE` | 全部已编译 kind | 类别过滤 |
| `TRACE_FROM_CYCLE=<n>` / `TRACE_FROM_INST=<n>` | 0 | 窗口下界（含） |
| `TRACE_TO_CYCLE=<n>` / `TRACE_TO_INST=<n>` | 无上界 | 窗口上界（含）；`from > to` 报错退出 |
| `TRACE_PC=lo-hi` / `TRACE_ADDR=lo-hi` | 全空间 | 范围过滤 |
| `TRACE_STDOUT=1` | 0 | 逐条刷屏（v0.5 起**也管 `ITRACE=1` 的历史回显**） |
| `TRACE_DUMP=1` | 0 | 正常结束时 dump 环到 stdout |
| `WAVE_SLICE=<cycles>` | 0（关） | 波形分片周期数 |
| `WAVE_KEEP=<k>` | 4 | 保留最近几片 |

> **T3/T4 落地**：上表**全部参数已实现**（T1 只落了 `TRACE_FILE` 的环境变量写法）。
> * 参数解析仍在 `Config::parse` 一处收口，结果装进 `TraceConfig`（`include/core/Config.hpp`），
>   由 `Tracer::configure()` 一次应用到门控/过滤/路径/回显，并**只在显式给过参数时**回显一行摘要。
> * `TRACE_FILE` 现在两种写法等价：`TRACE_FILE=<path>`（参数）与环境变量 `TRACE_FILE`（T1 起就有，
>   脚本/一次性实验方便）。优先级：**参数 > 环境变量 > `SIM_BIN_DIR` > `/proc/self/exe` 兜底**。
> * 参数校验是"严格报错"风格（与 `CYCLES=`/`STALL=` 一致）：非法字母、上界小于下界、非 0/1、
>   `WAVE_KEEP=0` 都会打印 `ERROR: …` + usage 并 `exit(1)`，不静默按默认值跑。
> * `WAVE_SLICE/WAVE_KEEP` 在 `SIM_WAVE=0` 的构建里只被解析、不产生任何动作（没有波形代码）。

## 8. 代码改动清单（文件级）

| # | 动作 | 文件 |
|---|---|---|
| 1 | 新增 `class Tracer`（环 + mmap + 过滤 + `emit` + 历史回显 + `dump`）；capstone 由 `Tracer` 在 `on_init()` 初始化 | 新增 `include/core/Trace.hpp`、`src/core/trace.cpp`；改 `include/Simlator.hpp`、`src/Simulator.cpp` |
| 2 | **删除旧 TRACE 逻辑**（决策 #11）：`InstTracer` 类与实例、`iring_buf[16][256]`、`push_irring()`、`print_irring()` 全部删除；itrace 观察者只剩“格式化一行 + 写 `npc_state.logbuf` + `tracer().emit(I,…)`”；`src/utils/disasm.cpp` 的 `InstTracer::*` 改为自由函数 | `include/monitor/itrace.hpp`（定义删除后本文件可整体删除）、`src/monitor/itrace.cpp`、`src/utils/disasm.cpp`、`src/monitor/monitor.cpp`（注释同步） |
| 3 | MTRACE 观察者（npc：DPI 路径；SoC：FLASH/MROM，DRAM 标"待 tap"） | 新增 `src/monitor/mtrace.cpp`；改 `src/platform/npc.cpp`、`src/platform/SoC.cpp` |
| 4 | DTRACE 观察者 + 设备表 | 新增 `src/monitor/dtrace.cpp`、`include/core/DeviceMap.hpp`、`src/device/devicemap.cpp`；改 `src/device/serial.cpp` |
| 5 | `E` 事件：difftest mismatch / 监视点 / 看门狗 / fatal trap | 改 `src/cpu/dut.cpp`、`src/monitor/watchdog.cpp`、`src/monitor/sdb/watchpoint.cpp`、`src/Simulator.cpp` |
| 6 | 装配（I/M/D + 事件）；**顺序约定：I 先（它写 logbuf），M/D/E 之后**，不动现有相对顺序 | `src/core/observers.cpp` |
| 7 | 开关/参数/路径注入 | `include/simconfig.h`、`Makefile`、`include/core/Config.hpp`、`src/core/config.cpp` |
| 8 | WaveTrace 分片 | `src/Simulator.cpp`（`update_wave()`）；`Makefile` 无需改 |
| 9 | FTRACE（延后） | 新增 `src/monitor/ftrace.cpp`；填 `src/monitor/sdb/elf_parse.cpp` |
| 10 | 文档登记 | `simenv/README.md`（文档地图）、`docs/DESIGN.md`（开关表） |

> **T1 已落地第 1、2 项**（`include/core/Trace.hpp` + `src/core/trace.cpp`，旧 ITRACE 私有环整体删除）与第 7 项的**编译期**部分（`TRACE_RING`、`SIM_BIN_DIR`）。
>
> **T2–T4 落地情况（逐行对本表）**：
>
> | # | 本表条目 | 落地 |
> |---|---|---|
> | 1 | `Tracer`（环/mmap/过滤/emit/dump） | ✅ T1 建、T3 扩（`configure()`、`TraceFilter`、`wanted*()`、`trace_event()`、`trace_format_body()`） |
> | 2 | 删旧 TRACE 逻辑 | ✅ T1（决策 #11）；T2 只把 itrace 里的 body 拼装换成 `trace_format_body()` |
> | 3 | MTRACE 观察者（npc: DPI；SoC 待 tap） | ✅ **不是观察者**：`src/monitor/mtrace.cpp` + `npc_pmem_read/write` 里调（理由见 §2.1 的 T2 订正）；SoC 仍待 T5 |
> | 4 | DTRACE + 设备表 | ✅ `src/monitor/dtrace.cpp` + `include/core/DeviceMap.hpp` + `src/device/devicemap.cpp`；改 `src/device/serial.cpp`（npc UART 写口） |
> | 5 | `E` 事件（difftest/监视点/看门狗/fatal trap） | ✅ 改 `src/cpu/dut.cpp`、`src/monitor/watchdog.cpp`、`src/monitor/sdb/watchpoint.cpp`、`src/monitor/monitor.cpp`；**`src/Simulator.cpp` 只加了 `sample_now()`**（E 行的 pc/inst 现采活信号，见 §3.2 的 T2 订正）；另外 `src/device/serial.cpp` 的未知 MMIO 地址也记一条 |
> | 6 | 装配（I/M/D + 事件），顺序约定 | ✅ I 仍在 `src/core/observers.cpp`（顺序未动）；M/D 的触发点在平台 DPI 外壳（一处）；E 在各自诊断点；`run_smoke.sh` 的 T7 已把 `mtrace_*`/`dtrace_*`/`trace_event` 加进"不许出现在引擎里"的守卫 |
> | 7 | 开关/参数/路径注入 | ✅ 编译期 T1 已落；运行期 `TRACE_*`（T3）+ `WAVE_*`（T4）全落在 `Config::parse` |
> | 8 | WaveTrace 分片 | ✅ 但位置改为两个**平台适配器**（`wave_slice_step()`），不是 `Simulator.cpp` —— 理由见 §5 的 T4 订正 |
> | 9 | FTRACE（延后） | ⛔ 仍在 T5 |
> | 10 | 文档登记 | ✅ 本文 + `docs/refactor-history.md` §10 + `docs/DESIGN.md` + `README.md` |

## 9. 不做的事（反模式清单）

- 每种 trace 各开一个环 → 丢因果时序。
- trace 状态放观察者私有成员 → 多类要共享；ITRACE 现在的 `InstTracer` 私有环正是要收敛的反例。
- 每拍热路径引入虚函数/动态分配/`std::string` → `emit` 用栈缓冲 + `vsnprintf`（先拼进 160 B 栈缓冲，再拷进条目）。
- 继续用 `npc.h` 的 `INSTLOG/MEMLOG/IOLOG` 宏（直接 printf、带 `[文件:行号]` 前缀、风格冲突）→ 标记废弃。
- 改 `Parsed arguments:` 格式、在默认路径打印新行、动 `VCD_FILE`/`PERF_FILE` 的落盘位置 → 都是对拍基线。
- 让 trace 反过来驱动 difftest（只允许**标注** `skip_ref`）。
- 现在就抽 `ISimModule` 之类公共基类（Trace 与 Perf 的数据模型差异太大，强行抽象会成负担）。

## 10. 决策表（2026-10-01 敲定）

12 条全部有结论；标「按推荐」的是用户表示看不懂、先按本文推荐执行（白话解释见 §14）。

| # | 议题 | 决策 | 落地影响 |
|---|---|---|---|
| 1 | I 行带写回值 | **带**（`; rd<=val`） | §3.2 照此实现 |
| 2 | M/D 的 PC/inst 相关性 | **按推荐**：v1 用「在飞快照」+ T0 实验量偏差（§14.1） | §3.3 不变；T0 产出偏差数据 |
| 3 | `E` 事件 | **入同一环** | §3.2 E 行 + §8 第 5 行照此实现 |
| 4 | 默认逐条刷屏 | **否** | §4.4 不变（`TRACE_STDOUT=1` 才刷） |
| 5 | 落盘机制 | **按推荐**：mmap 环形文件（§14.2） | §4 不变 |
| 6 | 环容量 / 进 variant | **1024 条 / 进 variant** | §7 编译期表不变 |
| 7 | 文件命名 | **`<isa>-<platform>-<prog>.trace`** | §4.3 不变（含去掉尾部 `-<isa>-<platform>` 的规则） |
| 8 | 设备表兼管 `skip_ref` | **按推荐**：设备表是唯一地址真相源，暂不替换 RTL 的显式 `skip_ref()` 调用（§14.3） | §6 不变 |
| 9 | WaveTrace 方案 | **按推荐**：滚动分片（§14.4） | §5 不变 |
| 10 | 文档位置 | **`simenv/docs/Trace_design.md`** | 已就位；README 文档地图与目录树已登记 |
| 11 | 旧 TRACE 逻辑 | **彻底移除、全部搬进 `Tracer`，不留双轨** | 见 §10.1；§3.5 / §8 / §11 已同步 |
| 12 | 条目结构 | ~~结构化字段 + 文本同时存~~ **v0.4 订正：只存"定宽文本行"**（结构化字段本来就在文本列里；二进制那份让文件不能 `cat`/`grep`/编辑器查看） | §4.1 |

### 10.1 #11 的落地口径（本设计唯一的有意破坏性变更）

- **删除**：`InstTracer` 类与其实例、`iring_buf[16][256]`、`push_irring()`、`print_irring()`、`IRING_SIZE`；`include/monitor/itrace.hpp` 清空后**整体删除**（capstone 依赖转由 `core/Trace.hpp` 承接）。
- **保留（属于契约，不得动）**：① `npc_state.logbuf` 的内容与写入时机（`src/monitor/sdb/watchpoint.cpp:100` 读它，且监视点观察者排在 ITRACE 之前 → 读到的是上一条退休指令）；② `ITRACE=1` 时每退休拍一行 stdout 的历史回显（**逐字节不变**；T1 的实现口径：由观察者格式化那一行、经 `Tracer::Record::echo` 交给 `Tracer::record()` 在**同一时间点原样 `fputs`**，沿用 `npc_state.logbuf` 的截断结果）；③ `src/core/observers.cpp` 里观察者的**相对顺序**不变。
- **迁移**：`src/utils/disasm.cpp` 里 `InstTracer::init_disasm/disassemble` 改为自由函数，由 `Tracer` 在 `on_init()` 调用（capstone 初始化的时机与打印保持现在的位置）。
- **必然变化（有意）**：`on_report()` 的环 dump 从「16 条彩色文本」变成「统一格式的最近 N 条（I/M/D/E 交错）」。基线在 T1 收尾时**一次性重冻**，并在 `docs/refactor-history.md` 记一笔。
- **不做**：不保留 `#if SIM_ITRACE` 的旧双轨路径、不做兼容层、不动 `ITRACE=` 开关本身（它仍是 ITRACE 的编译期开关）。

## 11. 实施顺序与验收判据

| 阶段 | 内容 | 验收 |
|---|---|---|
| T0 | 冻结本设计 + 量 M/D 的相关性偏差（DPI 里对照 `snap_commit.pc` 与 `PC_current`，一次性实验） | ✅ 数据写回 §3.3.1（dummy/prime 逐 pc 直方图一致，判据 ① 可用；"opcode==LOAD" 被判掉） |
| T1 ✅ | `Tracer` 基础设施 + **删除旧 TRACE 逻辑**（决策 #11） | 已交付（2026-10-01，证据见下） |
| T2 ✅ | MTRACE（npc DPI）+ `E` 事件（difftest mismatch / 看门狗 / 监视点 / trap） | 已交付（2026-10-01，证据见下） |
| T3 ✅ | DTRACE（设备表）+ 运行期过滤参数 | 已交付（2026-10-01，证据见下） |
| T4 ✅ | WaveTrace 滚动分片 | 已交付（2026-10-01，证据见下） |
| v0.5 ✅ | 列名行 + body/note 对齐 + 默认不回显 + 窗口上界（2026-10-03） | 已交付（证据见下「v0.5 交付证据」） |
| T5 | FTRACE（ELF 符号）+（可选）SoC 的 MTRACE tap | 未开始 |

**T1 交付证据（2026-10-01）**

| 判据（本表原文） | 实测结果 |
|---|---|
| `make` 三处 0 告警 | `build/npc`、`build/npc-itrace`、`build/SoC` 三个目录 `grep -c 'warning:'` = 0 |
| 默认路径无新文件、无新 stdout 行 | 默认构建跑 6 例：`simenv/build/npc/*.trace` 不存在；stdout 与改动前逐字节一致（仅差堆地址/`Build time` 两条归一化项） |
| `ITRACE=1` 的逐条回显逐字节一致 | 改动前基线 `/tmp/t1_base_itrace_dummy.log`（621 行）vs 改动后：除上述两条归一化项外**逐字节相同** |
| `on_report` dump 按新格式重冻 | 看门狗路径输出 `---- trace (last 112) ---- … ---- end of trace ----`，正文是统一的 `I` 行（旧实现是 16 条彩色 `[Iring]` 文本）→ 已在 `docs/refactor-history.md` 记录 |
| 冒烟 `PASS=14 FAIL=0` + 双平台 12 例对拍 | 见 `docs/refactor-history.md` 的 T1 小节（含 T7 假通过修复） |

**T1 顺带发现/修掉的坑**

- `simenv/tests/run_smoke.sh` 的 T7 是**静默假通过**（grep 目标 `src/NPC.cpp` 已改名 `Simulator.cpp`，`2>/dev/null` 吞掉报错 → `hits` 恒空）。已指回 `src/Simulator.cpp`、关键字表改为 `trace_disassemble|trace_init_disasm|tracer\.record|#if SIM_*(DIFFTEST|WATCHPOINT|ITRACE|MTRACE|DTRACE|FTRACE)`，并新增"旧 ITRACE 环不许回流"的守卫。
- 同文件里的旧路径全部过期（`npc/build/...`、`sim_TopMiniRV`、`make -C npc`），回归**跑不起来**；已随 T1 同步（README / `docs/DESIGN.md` 同步修）。
- 注入 `-DSIM_BIN_DIR="$(BUILD_DIR)"` 要写成 `-D\\\"…\\\"`（三层引号）：Verilator 会把 `-CFLAGS` 原样写进生成的 `V*.mk`，少一层引号就会让编译器看到裸路径（`expected primary-expression before '/'`）。
- 删 `include/monitor/itrace.hpp` 后，旧 obj 目录里的 `itrace.d` / `disasm.d` 仍指向它 → 先 `find simenv/build -name 'itrace.d' -o -name 'disasm.d' -delete` 再编。

- 回归节奏遵守仓库工作流：**只在每阶段收尾**跑一次 `simenv/tests/run_smoke.sh --build`（预期 `PASS=14 FAIL=0`）+ 双平台 12 例对拍（逐字节一致），把证据贴进结论；阶段内的小步改动只要 `make` 通过即可继续。
- 改动 `simenv/include/**` 后若 `make` 判成"已是最新"，先清 obj 再编；对拍前确认二进制是刚编的。
- ✅ **T7 的空转假通过已修（T1）**：原 grep 目标是 `simenv/src/NPC.cpp`（已改名 `Simulator.cpp`），`2>/dev/null` 把报错吞了 → `hits` 永远为空 → 检查恒过。现在指回 `src/Simulator.cpp`，关键字表同步（去掉 `push_irring|print_irring`，改用 `trace_disassemble|trace_init_disasm|tracer\.record`），并加"旧 ITRACE 环不许回流"守卫。
- ✅ **过期路径已同步（T1）**：`simenv/tests/run_smoke.sh`（`simenv/build/*` 二进制名、`make -C simenv`、T6 输入集）、README、`docs/DESIGN.md` 里的 `npc/Makefile`、`sim_TopMiniRV` 已全部改成 `simenv/Makefile`、`sim_TopNPC`。

**T2–T4 交付证据（2026-10-01）**

| 判据（本表原文） | 实测结果 |
|---|---|
| T2：dummy 的 `putch` 循环能看到 `M`/`D` 记录 | 环文件 `count=133`、`kind_mask=0xe`；解出的内容 **M=107 / D=26**，与 T0 预测（66 load + 41 RAM store；26 次 UART 写）**逐个吻合** |
| T2：短 `CYCLES`/`STALL` 下能复现 `E` 事件 | `CYCLES=500` 跑 dummy → dump 末行 `E 0000000500 0000000112 800000a4 00060793 watchdog: cycle budget CYCLES=500 exceeded`；`STALL=5` → `E 0000000018 0000000004 80000050 00112423 watchdog: no instruction committed in the last 5 cycles`；监视点（`w $pc` + `c`）→ `E … watchpoint #0 $pc = 0x80000044`；BAD TRAP（自造 `addi a0,x0,1; ebreak` 镜像）→ `E 0000000151 0000000038 800000a4 00100073 BAD TRAP exit code=1` |
| T2：环文件可读、顺序正确 | 自写解析器逐条读：header（magic/version/entry_size=192/nents=1024/isa/platform/prog/build_time/args）+ `count/next` 与条目内容一致；`cycle/inst_nr` 单调不减，`E` 行是该场景的最后一拍（**v0.4 订正**：头部已是文本行 `#SIMTRACE v2 …` + `count=… next=…`，按 §4.1 读，`grep` 即可） |
| T3：过滤参数生效 | `TRACE_KINDS=M` → `kind_mask=0x2`、环里只有 107 条 M；`TRACE_KINDS=D` → `0x4`、只有 26 条 D；`TRACE_FROM_INST=500` → 17 条；`TRACE_FROM_CYCLE=2400` → 6 条；`TRACE_PC=80000098` → 26 条（全是该 pc 的写）；`TRACE_PC=80000020-80000050` → 3 M + 26 D（D 的 pc 落在区间内）；`TRACE_ADDR=80008f00-80008fff` → 15 条；参数非法一律 `ERROR: …` + `exit(1)`（6 个反例逐个验过） |
| T3：`TRACE_KINDS=MD` 时"文件里没有 `I` 行且明显变小" | **口径订正**：环文件是定长的（196864 B；**v0.5 后头部 256→448，故为 197056 B**），"变小"体现在 **`count` 与内容**：默认 133 条 → `TRACE_KINDS=M` 107 条 → `TRACE_KINDS=D` 26 条；`I` 行在 M/D-only 的构建里根本不存在（无 ITRACE 观察者），在 IMDE 构建里由过滤挡掉 |
| T4：崩溃/看门狗结束时最后一片存在且能被 GTKWave 打开 | npc：`WAVE_SLICE=100 WAVE_KEEP=3` 跑完只剩 `_cat0023/24/25.vcd`，时间区间首尾相接（`#4600-4799`/`#4800-4999`/`#5000-5031`），三片 `vcd2fst` 严格解析通过；SoC：`WAVE_SLICE=2000 WAVE_KEEP=2` → 只剩 `_cat1307/1308.vcd`（各 4000 / 3652 个时间戳），同样解析通过 |
| 回归：默认路径零变化（对拍） | 双平台 12 例（npc/SoC × dummy,sum,fib,crc32,mersenne,prime）与 **T1 二进制**归一化后 **IDENTICAL=12 / DIFF=0**；`ITRACE=1` 逐条回显 621 行逐字节一致（**v0.5 起这条要带 `TRACE_STDOUT=1` 跑** —— 默认已不回显，§3.5） |
| 构建 0 告警 | `build/npc`、`build/npc-mtrace-dtrace`、`build/npc-itrace`、`build/npc-mtrace-diff`、`build/npc-trace-mtrace-dtrace`、`build/SoC`、`build/SoC-trace-mtrace-dtrace` 全部 `grep -c 'warning:'` = 0 |
| 冒烟 | `bash simenv/tests/run_smoke.sh --build` → `PASS=14 FAIL=0`（T7 已加固：`mtrace_*`/`dtrace_*`/`trace_event` 不许出现在引擎里） |

**T2–T4 有意破坏性变更（基线重冻）**

| 场景 | T1 基线 | T2 之后 |
|---|---|---|
| 看门狗 dump | `---- trace (last 112) ----`，末行是 `I …` | `---- trace (last 113) ----`，末行是 `E … watchdog: …`（事件行成为现场的最后一条） |
| BAD TRAP 输出 | 只有 `HIT A BAD TRAP!` 一行，**不 dump 环** | 先记 `E … BAD TRAP …`，再 `HIT A BAD TRAP!`，然后 dump 环（"崩溃现场"不再只有看门狗有） |
| 默认路径（无 TRACE 开关） | —— | **零变化**（12 例对拍逐字节一致；环不存在/不打印） |

**T2–T4 顺带发现与修掉的坑**

- **`ITRACE=0` 的构建里 capstone 从未初始化** → 第一个 M 行就段错误（`cs_disasm_dl` 是空函数指针）。
  根因是 T1 把 `trace_init_disasm()` 挂在 ITRACE 观察者的 `on_init()` 上，而 M/D 构建里没有这个观察者。
  修法：`trace_init_disasm()` 改成**幂等**，并在 `trace_format_body()` 里惰性调用（ITRACE=1 的初始化时机与打印位置不变，基线不受影响）。
- **UART 的 `wmask` 是"按字节展开"的 32 位掩码**（`UART.sv:14-21`），与 `npc_pmem_write` 的 4 位 strobe 不同口径：
  D 行按 32 位打、M 行按 4 位打（§3.2 的 T3 订正），`len` 分别按"字节通道"与"popcount"算。
- **`ebreak`/致命 trap 的钩子是在 RTL 译码组合逻辑里被调的**：宿主每拍快照这时还停在上一条指令
  （实测 `E` 行的 `inst` 列差一条）→ 新增 `Simlator::sample_now()` 在钩子里现采一次活信号。
- **编进复位窗口的小程序**（3 条指令就 `ebreak`）会在 `reset_sequence()` 的"复位释放后 hold 段"里跑完，
  此时宿主统计还没开始计数（打印出 `exec [0] inst cost [0] cycles`）。造测试镜像时要**先垫几十条指令**，
  否则现象会被误当成 bug。
- **预存在缺陷（T1 就点过，仍未修）**：`body` 列的反汇编是**乱码/为空**。根因这次查清了：
  编译期头文件是 `/usr/local/include/capstone/capstone.h`（**capstone 6.0**），运行时 `dlopen` 的却是
  仓库里的 `nemu/tools/capstone/repo/libcapstone.so.5`（**capstone 5.0**）→ `cs_insn` 结构体布局不一致，
  `mnemonic/op_str` 读的是错位的字节。**与本阶段无关**（S3/S4 的 `itrace.log` 同样如此），
  建议单独一笔修（两条路：让 dlopen 的 .so 与头文件同版本，或给 `dlopen` 路径加 env 覆盖 + 启动自检）。


**v0.5 交付证据（2026-10-03）**

改动范围：`include/core/Trace.hpp`（列布局常量 + `kTraceColsWidth` 注释）、`src/core/trace.cpp`（`format_cols_line()`、
`fputs_trimmed()`、`dump()`）、`src/monitor/{itrace,mtrace,dtrace}.cpp`（body/note 第 6/7 列组装）、
`include/core/Config.hpp` + `src/core/config.cpp`（`TRACE_STDOUT` 默认 0、`TRACE_TO_*` 闭区间）。
构建：`build/npc`、`build/npc-itrace`、`build/npc-noperf-itrace-mtrace-dtrace`、`build/SoC` 重编 → `warning:` **0**。

判据（npc 平台，dummy = `dummy-riscv32e-npc.bin`，本次重建的镜像）：

| 判据 | 实测结果 |
|---|---|
| 环文件第 3 行是列名行、列起点与 §3.1 一致 | `head -c 448 <f> \| tail -c +257` = **192 B**、末字节 `\n`；内容 `# cycle      inst_nr    pc       inst     body … note`。列起点实测：`#`@0 / `cycle`@2 / `inst_nr`@13 / `pc`@24 / `inst`@33 / `body`@42 / `note`@68 —— I 行的 `;` 落在 68 列、值在 70 列；M/D 行的 note 直接起于 68 列 |
| 第 6/7 列逐列对齐 | dump 里 `I 0000000001 0000000001 8000000c 038000ef jal 0x38 … ; ra<=0x80000010`：body 从 42 列起、右补空格到 26 字符宽、note 起于 68 列；M 行（`W M[80008ffc]<-80000010 len=4 mask=0xf`）的 note 同样起于 68 列 —— 不同行长度的行之间也对齐 |
| 文件尺寸不变 | 197056 B = 448（192+64+192）+ 1024×192 |
| 定宽 vs 剪裁 | **文件**每行 191 字符 + `\n`（补空格，见上「文件长这样」）；**stdout**（dump / `TRACE_STDOUT=1`）行尾不留空格（`fputs_trimmed()` 剪裁） |
| 默认不回显 | `build/npc-itrace`（= Makefile 默认 `ITRACE=1`）跑 dummy：stdout **65 行、`[cycle=` 行 0**；环文件照旧落盘（`build/npc-itrace/riscv32e-npc-dummy.trace`）。`ITRACE=0` 变体（`build/npc`）不落盘 |
| `TRACE_STDOUT=1` 全回显、且逐字节等于迁移前 | 同上二进制 + `TRACE_STDOUT=1`：1426 行 = 65 + 1（摘要 `[trace] kinds=IE ring=1024 … stdout=1 dump=0`）+ **1360 条**记录；其中 1360 行 `[cycle=…]` 与**迁移前基线二进制**的 1360 行 `cmp` **逐字节相同**（不做任何归一化） |
| 过滤窗口是闭区间 | `TRACE_TO_INST=50` → `count=50`、末条 `inst_nr=50`；`TRACE_FROM_INST=100 TRACE_TO_INST=200` → `count=101`、首条 `inst_nr=100`、末条 `inst_nr=200`；`TRACE_FROM_CYCLE=1000 TRACE_TO_CYCLE=1200` → `count=46`、首条 `cycle=1001`、末条 `cycle=1197`（该镜像没有正好第 1000 拍退休的指令） |
| 非法窗口 | `TRACE_FROM_INST=200 TRACE_TO_INST=100` → stderr `ERROR: TRACE_FROM_INST= is above TRACE_TO_INST=`、rc=1、**不建环文件**（`TRACE_FILE=/tmp/bad.trace` 没被创建） |
| dump 带列名行、且不再多一个空行 | `CYCLES=500`（程序参数）触发看门狗：`---- trace (last 113) ----` 的**下一行就是列名行**（剪裁过、无行尾空格），随后是记录、`---- end of trace ----` 收尾（修复前这里会多出一个空行，见「顺带修掉的坑」） |
| 对拍（默认路径零变化） | 双平台 12 例逐字节一致（见下） |
| 冒烟 | T2 + T7 + npc 6 例 + SoC 5 例 → `PASS=13 FAIL=0`（T6 只在 `--build` 路径跑，故文档口径的 14 = 13 + T6；本轮 `--build` 卡在工作区的 `include/npc.h` 改动上，见「本轮的流程/环境问题」） |

**对拍（v0.5 树 vs 迁移前基线，逐字节）**

基线：`git worktree add --detach /tmp/v05base HEAD`（HEAD 的树 = v0.5 之前，**只读**，不动历史），
在 worktree 里编出 `ITRACE=0` / `ITRACE=1` 两套二进制（额外补了一条与本工作区一致的 capstone 头路径）。

| 平台 | 用例 | 结果 |
|---|---|---|
| npc | dummy, sum, fib, crc32, mersenne, prime | **IDENTICAL 6/6** |
| SoC | dummy, sum, fib, crc32, mersenne, prime | **IDENTICAL 6/6** |

归一化只抹四类“必然不同”的东西（脚本 `/tmp/norm_sim.sh`）：ANSI 色码、日志前缀里的绝对路径、`pmem host ptr` 堆地址、
`Build time` 时间戳 —— PC / 寄存器 / inst 计数 / 程序输出等**仿真语义字符一律保留**。
ITRACE 回显那条对拍不用归一化：1360 行 `[cycle=` 直接 `cmp` 相同。

**v0.5 顺带修掉的坑**

- **`fputs_trimmed(fp, cols, kTraceColsText)` 传错长度**：第二参要的是**文本宽度**（不含结尾 `\n`，=191），
  传了缓冲长度（192）→ 缓冲末尾的 `\n` 被当正文打出来，dump 里因此**多出一个空行**。
  修法：新增 `kTraceColsWidth = kTraceColsText - 1`，并把“宽度 vs 缓冲长度”的区别写进 `Trace.hpp` 与
  `fputs_trimmed()` 的注释（实测踩到过）。
- 镜像：本轮按 §「回归验证」的口径用 `make -C am-kernels/tests/cpu-tests ARCH=riscv32e-{npc,SoC}`（各 **35** 例）
  重建了 cpu-tests 镜像（此前被清得只剩 dummy）。注意这条流程**不替换 `MAINARGS` 占位串**，
  dummy 会原样打印 `the_insert-arg_rule_in_Makefile_will_insert_mainargs_here` → UART 字符数变多，
  条数（本轮 dummy：I=1360、M+D=361）**不能和 T2 时代记的 133/107/26 直接比**；这只影响条数，不影响行为。

**本轮的流程/环境问题（待决策，未改）**

1. `simenv/tests/run_smoke.sh` 里写死 `build/npc` / `build/SoC`（= `ITRACE=0` 变体），而 Makefile 的默认已是
   `ITRACE ?= 1`（→ `build/npc-itrace`）→ 直接 `bash simenv/tests/run_smoke.sh --build` 会停在
   `make: 没有规则可制作目标 … build/npc/sim_TopNPC`。当前跑法是显式带 `ITRACE=0`（环境变量会被 `make` 的 `?=` 收下）。
   要么把脚本路径改成 `npc-itrace`/`SoC-itrace`，要么在脚本里钉死 `ITRACE=0` —— 请定。
2. `simenv/README.md` 的开关表里 `ITRACE=1` 一行的“默认”仍写 0，与 Makefile 的 `ITRACE ?= 1` 不一致（v0.4 改默认时没同步）。
3. **`--build` 目前编不过**（与本改动无关）：工作区 `simenv/include/npc.h` 刚被改成只留 `extern "C"` 声明
   （去掉了 `#include "common.h"` 与 `SIMLOG/IOLOG/MEMLOG/INSTLOG` 宏），于是 `src/monitor/sdb/expr.cpp:1`
   （`#include "npc.h"` 第一行，后面用到 `uint32_t`/`word_t`/`vaddr_t`/`ARRLEN`）**编译失败**：
   `npc.h:6:17: error: variable or field 'handle_mem_access_error' declared void`（`uint32_t` 未声明）。
   要么让 `expr.cpp` 自己 `#include "common.h"`（或 `<cstdint>`），要么在 `npc.h` 里补回该包含。
   本轮 v0.5 的证据都来自那个改动**之前**（18:45–18:52）编出的二进制，无 `--build` 的冒烟因此仍可用。



`Tracer`（事件流/文本/环形/崩溃取向）与 `Perf`（结构化采样/列式/全量/绘图取向）**同构但分离**：共享"装配模式"与"产物策略"，不共享类。现在就留三道缝隙：

1. `core/OutputPaths.hpp`：产物路径/命名公共工具（`isa-platform-prog` 前缀 + 目录策略），Trace 与 Perf 共用。
2. 引擎三挂点：`on_cycle`（采样） / `perf_report()`（正常结束，见 `Simulator.cpp:32-60`） / `report_diagnostics()`（崩溃）。
3. 自描述文件头：trace 的 header 与 perf 的 CSV 列头同一套规矩（列名/单位/版本），第三方脚本（gnuplot/python）才能稳定解析。
   —— trace 侧**已落地（v0.5）**：文件头第 3 行是列名行，`dump()` 的首行说明后也带一份（§4.1/§4.4，
   同一个 `format_cols_line()` 生成，不会两处走样）；perf 侧还只有 `VCD_FILE`/`PERF_FILE`，CSV 列头待做。

`Perf` 建议形态（不在本次实现）：`class Perf { void declare_column(name, unit, desc); void sample(key, value); void flush_csv(path); }` + 采样本体（计数器/直方图）。

## 13. 附：调研证据（本轮读码/实测）

- 观察者与装配：`include/core/Observer.hpp`、`src/core/observers.cpp`
- ITRACE 现状与监视点契约（T1 前）：`src/monitor/itrace.cpp`、`include/monitor/itrace.hpp`（已删）、`src/monitor/monitor.cpp:13-22,58-73`、`src/monitor/sdb/watchpoint.cpp`
- 空壳开关：`include/simconfig.h`、`Makefile:27-59,85,96-99,129-131`、`include/npc.h:23-46`
- DPI 边界：`src/platform/npc.cpp:136-147`、`npc/vsrc/core/RAM.sv:1-2`、`npc/vsrc/core/UART.sv:94-98`、`npc/vsrc/core/Timer.sv:1`、`src/device/serial.cpp:7-38`
- RTL 调试信号：`npc/vsrc/core/ysyx_26020061.sv:82-88`、`include/dut_top.h:16-23`、`build/npc/obj/TopNPC/VTopNPC___024root.h:81,83,99`
- 总线/流水线时序：`npc/vsrc/core/LSU.sv:100-121`
- SoC：`src/platform/SoC.cpp:29-35,138-140,193-206`
- 引擎：`src/Simulator.cpp:32-60,139-152,196-222`、`include/Simlator.hpp`
- 命令行：`include/core/Config.hpp`、`src/core/config.cpp:40-116`
- 波形：`verilated_vcd_c.cpp:135-190,182`、`verilated_vcd_c.h:120,286`
- 实测规模：dummy 555 inst / 2485 cycles（CPI 4.48）；prime 53108 inst / 212509 cycles（CPI 4.00）
- **T1 实测（2026-10-01）**：
  - 环文件尺寸 = **196864 B = 256 + 1024×192**（**v0.5 后 197056 B = 448 + 1024×192**，§4.1），与 §4.1 的布局逐字节吻合；头部两行 = `#SIMTRACE v2 ring=1024 kinds=IE isa=riscv32e plat=npc …` + `count=… next=…`（v0.4 后的口径；v1 当时是 `magic/version=1/entry_size=192/nents=1024/kind_mask=0x9(I|E)` 的二进制头，信息量等价；**v0.5 起是第 3 行列名**）。
  - dummy 一条 I 行实例：`I 0000000001 0000000001 8000000c 038000ef ; ra<=0x80000010`（`body` 空 = 当前 capstone `dlopen` 库里助记符为空，见下条）。
  - 回绕：mersenne 跑完 `count=25370`、`next=794`（= 25370 mod 1024），覆盖最旧的语义正确。
  - 崩溃安全（§4.2 的验证）：`SIGSTOP` 一个仍在跑的进程时，**磁盘上已有 `count=258` 条**；`SIGKILL(-9)` 之后读到 `count=259` 且内容完整 —— 没有任何 flush/atexit/信号钩子参与。
- **预存在的小瑕疵（T1 未动，T2 查清根因）**：`dlopen` 出来的 capstone 对当前这批指令返回的 `mnemonic` 为空（只给得出 `op_str`，如 `-0xc`），因此 `body` 列基本为空。这与 T1 无关（S3/S4 的 `itrace.log` 就是这样），但会明显影响 M/D 行的可读性。
  **T2 查明**：编译期头文件是 `/usr/local/include/capstone/capstone.h`（capstone **6.0**，`CS_API_MAJOR 6`），
  而运行时 `dlopen` 的是 `nemu/tools/capstone/repo/libcapstone.so.5`（capstone **5.0**，`cs_version()=5.0`）
  → `cs_insn` 布局不一致，`mnemonic/op_str` 读到错位字节；两条 `.so` 有同样问题的还有 `-lcapstone` 链接（实际命中的是
  `/usr/local/lib/libcapstone.a`，静态，与本缺陷无关）。**修法留作单独一笔**（见 §11 的"顺带发现"）。
- **T2–T4 实测（2026-10-01）**：见 §11 的"T2–T4 交付证据"表（M/D/E 行实例、T0 相关性数据在 §3.3.1、过滤参数矩阵、
  波形分片与 `vcd2fst` 校验、12 例对拍与 ITRACE 回显逐字节一致、7 套构建 0 告警）。

## 14. 附：白话解释（对应 §10 里 4 条「看不懂」）

### 14.1 #2 —— 「M/D 的 PC/inst 相关性」是什么问题？

想记录「哪条指令访问了内存」，麻烦在于 CPU 是**流水线**的：`sw a0, 0(t0)` 在流水线里跑 4 拍，第 2 拍发地址、第 3 拍发数据、第 4 拍才退休。而我们的访存钩子（DPI）是**在第 2/3 拍**被调用的——那一刻这条 store **还没退休**，旁边可能还有别的指令在飞。

于是有三种取法：

- **① 在飞快照（推荐）**：钩子被调用时顺手记「此刻 PC 端口上的值」。便宜、零改动，极端情况下可能记成相邻指令（差 1 条）。
- **② RTL 打标签**：让 RTL 把「这条访存属于哪条指令」一起带出来。**精确**，代价是在 RTL 加几根只读调试线（`public_flat_rd` 是现成通道），两平台通用。
- **③ 宿主配对**：事件先存起来，等对应指令退休那拍再配对输出。精确但复杂。

**所以 #2 不是「随便选」，而是先量再决定**：v1 用 ①，并在 T0 做一次实验（钩子里同时打印两个来源的 PC 比一比）。只差 0~1 条且不影响看 bug 就一直用 ①；差得多再花 RTL 的成本上 ②。

### 14.2 #5 —— 为什么用 mmap 存环形缓冲？

普通做法是「内存里开个 ring，崩溃时（信号处理 / `atexit`）写文件」。问题是**崩溃常常发生在写文件也不安全的时候**（栈爆了、堆坏了、被看门狗 `kill -9`）——那段代码可能根本跑不到。

mmap 的做法是：**文件本身就在磁盘上，内存只是它的一个视图**（`MAP_SHARED`）。每写一条记录，等于写进了内核页缓存；进程被杀掉时，**内核会照常把脏页写回文件**，我们什么都不用做。

好处：崩溃现场天然保真、不需要 flush、不需要信号处理；代价：文件永远只有 N 条（1024 × 192 B ≈ 192 KB），只保留最近一段——这正是我们要的「只保留最新 N 条」。

### 14.3 #8 —— 设备表为什么要兼管 `difftest_skip_ref()`？

`difftest` 是「和参考模型逐条比对」。但读 UART、读 CLINT 的 `mtime` 这类访存在参考模型里**没法复现**（时间会走、设备状态会变），所以 RTL 遇到这类访问会调 `difftest_skip_ref()` 说「这条别比」。

现在这个判断**硬编码在 RTL 里**（`Timer.sv` / `UART.sv` 各自显式调用）。设备表把「哪个地址属于哪个设备、是什么类型」集中成一张表（`uart@10000000`、`clint@10000000`、`mrom`、`flash`、`pmem`…）：DTRACE 就能写 `Dev#3 uart@10000000` 而不是裸地址；MTRACE 能标出「设备访存 vs 普通内存」；将来想改成「落在设备区间就自动 skip」也有依据。

**所以 #8 是「先立档案、不动行为」**：表先建、先给 DTRACE/MTRACE 用；**暂不去替换 RTL 里已有的显式 `skip_ref()` 调用**（那会动 RTL 行为，属于另一个话题）。

### 14.4 #9 —— WaveTrace 怎么做到「保留崩溃前一段波形」？

波形（VCD）的问题是**大**（几十万拍 = 几百 MB），而 Verilator **不支持倒带**（不能事后回溯「把崩溃前 1000 拍写下来」）。替代方案：

1. **滚动分片（推荐）**：每 N 拍**换一个新文件**接着录（Verilator 原生 `openNext()`，自动命名 `xxx_cat0000.vcd`、`xxx_cat0001.vcd`…），我们只保留最近 K 个、删最旧的。崩溃时「最后一段波形」= 最后一个分片，**且每片自带完整初值，能单独用 GTKWave 打开**。
2. **按字节切**：`rolloverSize(字节数)`，同一套机制，但「覆盖多少周期」不确定。
3. **重跑定位**：崩溃时打印「崩在第 T 拍」，再用 `CYCLES=T±窗口` 重跑只录那一段（npc 确定性，同镜像必然复现）。零常驻磁盘，适合 CI。

**所以 #9 就是选 1**；默认关闭（`WAVE_SLICE=0` = 现状单文件），不影响现有跑法。

### 14.5 一句话对照

| # | 一句话 | 一句为什么 |
|---|---|---|
| 2 | 访存事件的「归属指令」先用最便宜的办法取 | 先做实验量偏差，不值得为 1 条偏差改 RTL |
| 5 | trace 文件本身就是那个环形缓冲 | 崩溃时不用跑任何代码，内核帮我们保真 |
| 8 | 设备地址集中成一张表 | 一份表同时喂 DTRACE、MTRACE 和将来的 skip 判定 |
| 9 | 波形分段滚录、只留最近几段 | Verilator 不能倒带，但可以「分片 + 删旧的」 |
