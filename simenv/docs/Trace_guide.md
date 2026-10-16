# Trace 使用说明（simenv）

> **状态**：v1.0（2026-10-16）。**本文是 trace 的唯一权威**：格式、开关、怎么看现场。
> 设计理由与实施/验收证据在 [refactor-history.md](refactor-history.md) §9–§13；代码注释里的
> `见 docs/Trace_guide.md §N` 一律指本文。旧 `Trace_design.md` 已缩成指针页（含"旧 § → 现在在哪"对照表）。
>
> 一句话：**trace 不是"日志越多越好"，而是崩溃时能回答"最后发生了什么"**——一个 mmap 环形文件，
> I/M/D/E 共用一条交错时间线，崩溃时不需要任何 flush。

## 1. 五分钟上手

### 1.1 编一个带 trace 的二进制

```bash
make -C simenv ARCH=riscv32e-npc PERF=1 ITRACE=1 MTRACE=1 DTRACE=1 \
     "$PWD/simenv/build/npc-itrace-mtrace-dtrace/sim_TopNPC"   # 目标 = 产物绝对路径
# SoC：ARCH=riscv32e-SoC + "$PWD/simenv/build/SoC-itrace-mtrace-dtrace/sim_ysyxSoCFull"
```

- 目录名 = `$(PLATFORM)[-trace][-noperf]-itrace-mtrace-dtrace[-diff][-wp][-exprtest][-nort][-ringN]`：各段只在开启时出现（`PERF=1` 去掉 `-noperf`，`TRACE_RING=1024` 不加 `-ringN`）
  → 换开关就等于换一套产物，不会误用旧二进制。
- **目标必须写绝对路径**：相对写法（`build/npc-···/sim_TopNPC`）不报错，只会按“无需做任何事”复用旧二进制。
- **别用 `make -C simenv … sim`**：那个目标会触发 ysyx tracer 自动提交（切分支提交再切回）。

### 1.2 跑

```bash
BIN=simenv/build/npc-itrace-mtrace-dtrace/sim_TopNPC
$BIN TRACE_KINDS=IMDE --batch img.bin     # KEY=value 排在镜像路径之前
```

- 产物：`$(BUILD_DIR)/riscv32e-npc-<prog>.trace`（≈192 KB 定宽文本，`prog` = 镜像名去目录/扩展名，§3.3）。
- **默认零副作用**：一个 `TRACE_*` 都不给 → 不建文件、不加 stdout 行。
- 给了参数会回显一行摘要：`[trace] kinds=DE ring=1024 file=(default) stdout=0 dump=1`。

### 1.3 看现场（四招）

```bash
F=build/SoC-noperf-dtrace/riscv32e-soc-char-test.trace
head -3 $F                       # 头三行：注释行 / 计数行 count= / 列名行
head -6 $F | tail -3             # 最早的记录
for k in I M D E F; do printf '%s=%s ' $k $(grep -c "^$k " $F); done   # 各类条数
grep '^E ' $F                    # 事件行：死因
awk '/^I /{print $4}' $F | sort | uniq -c | sort -rn | head    # PC 热点：卡在哪 / 绕哪个循环
awk '{print substr($0,69)}' $F   # 所有 kind 的 note 列（M 的 R M[…]/D 的 W data=…/I 的 ; rd<=…）
```

- **别用 `wc -l` 数条数**：文件恒为 `TRACE_RING + 3` 行（未用槽位也占行）；数条数看 `count=` 或 `grep -c`。
- 崩溃**不用复现**：环是 mmap 的，`kill -9`/SIGSEGV 也留在磁盘上；看门狗/BAD TRAP 命中时会自动 dump
  `---- trace (last N) ----` … `---- end of trace ----`，**末行就是死因**（§3.2）。

### 1.4 配方表

| 想干什么 | 加这些参数 |
|---|---|
| 只记指令 | `TRACE_KINDS=I` |
| 只记某段周期 / 某段指令 | `TRACE_FROM_CYCLE=1000 TRACE_TO_CYCLE=2000` / `TRACE_FROM_INST=500 TRACE_TO_INST=600` |
| 只记某段 PC / 某段访存地址 | `TRACE_PC=80000000-80000fff` / `TRACE_ADDR=10011000-1001100f`（十六进制，单地址可只写一个） |
| 回显到 stdout | `TRACE_STDOUT=1`（会与程序输出交错，见 §7） |
| 正常退出也 dump 环 | `TRACE_DUMP=1` |
| 只留崩溃前一段波形 | `VCD=/tmp/k.fst WAVE_SLICE=100000 WAVE_KEEP=4`（需 `TRACE=1` 编译） |
| 让程序自己停下来取证 | `STALL=<拍>`（默认 200000 拍无退休指令）/ `CYCLES=<总拍>` |
| 什么都不记（默认） | 不加任何 `TRACE_*` |

## 2. 记录格式（唯一权威）

### 2.1 一行长什么样

```
<kind> <cycle> <inst_nr> <pc> <inst> <body:26> <note>
  0      2        13       24     33      42        68      ← 列起点（0-based）
```

| 列 | 起点 | 格式 | 说明 |
|---|---|---|---|
| `kind` | 0 | 1 字符 | `I` 指令 / `M` 访存 / `D` 设备 / `E` 事件 / `F` 函数（未实现） |
| `cycle` | 2 | `%010` 十进制 | 仿真周期（口径 = `statistic.cycle_nr`） |
| `inst_nr` | 13 | `%010` 十进制 | 第几条**退休**指令（口径见 §2.3） |
| `pc` | 24 | `%08x` 小写 | 无快照时用 `--------` 占位保列宽 |
| `inst` | 33 | `%08x` 小写 | 机器指令 |
| `body` | 42 | 自由文本，右侧补空格到 26 列 | 反汇编 / 设备描述 |
| `note` | 68 | 从第 68 列起 | 写回值、访存、`skip_ref`、事件文本 |

- 硬约束：**一行一条、无换行、无制表符、无 ANSI 色码、行尾无空格**；定长定列 → 直接 `awk`/`sort`/`grep`。
- 两个退化情形不补空格：`body` 为空只写 note、`note` 为空只写 body；超 160 B 在尾部置 `~` 标记截断。
- `body` 超 26 列时不截断（内容撑开该列，后续列逐行右移）——信息比整齐重要。
- 列起点由 `include/core/Trace.hpp` 的 `kCol*` 常量单点定义；**列名行**（文件第 3 行，`#` 落在 kind 列）由同一个函数生成，不会两处走样。

### 2.2 各 kind（触发点 / 数据来源 / 实例）

| kind | 触发点 | 数据来源 | 实例 |
|---|---|---|---|
| `I` | `on_commit`（仅退休拍） | `CoreSnapshot` 的 pc/inst + capstone 反汇编 + 写回值 | `I 0000006119 0000001351 800004e0 40c12083 lw ra, 0x40c(sp)          ; ra<=0x80000028` |
| `M` | npc 的 DPI 访存（`npc_pmem_read/write`） | DPI 实参 + 当拍活信号 pc/inst | `M 0000000043 0000000011 80000020 00112423 sw ra, 8(sp)              W M[80008ff0]<-80000058 len=4 mask=0xf` |
| `D` | 设备访问点（npc 目前只有 UART 写 `mmio_write`） | 实参 + 设备表（`Dev#idx` name base） | `D 0000003687 0000000820 8000003c 00a2a023 Dev#1 uart@10000000       W data=0x00000057 mask=0xffffffff byte='W' ; skip_ref` |
| `E` | 各诊断点：看门狗 / 监视点 / BAD TRAP / difftest 失配 / 致命 MMIO | 各处已有上下文 | `E 0000215939 0000000014 00000000 00008067 watchdog: no instruction committed in the last 200000 cycles` |
| `F` | 未实现（字母已占，等 `--elf` 符号表） | — | — |

（`I`/`M`/`D` 是 npc 跑 `dummy-riscv32e-npc.bin` 的实测行；`E` 是 SoC 跑 `char-test.bin` 的实测行。）

**I 行**：不记没退休的空拍（CPI≈4，会带来 3/4 噪声）；分支方向由 pc 变化隐含，不单列 `taken`；`; rd<=value` 只在真写回时给；写 CSR 时附 `; csr<name><-value`。

**M 行**：方向 `R M[addr]->data` / `W M[addr]<-data`；`len` = 使能的字节通道数；读的 `data` 是**总线整字**（不是符号扩展后的 load 结果），`len`/`mask` 告诉你怎么解读；`mask` 是 4 位 strobe（写）/ 由 funct3 推出（读）；`mode=DBG` 是 sdb 的 `x`/`p`/`*addr` 触发的宿主访存（调试噪声，分析前先剔掉）；`; op=0xNN` 只在归属指令看起来不像 load/store 时出现。实测读行：`M 0000003697 0000000822 800004d0 00144503 lbu a0, 1(s0)             R M[80008bd0]->646c726f len=1 mask=0x1`（整字 `646c726f`=“lord”，取哪个字节由 `len`/`mask` 告诉你）。

**D 行**：不带走 body（省一次反汇编）；`mask` 是 **32 位**（UART 把 `wstrb` 按字节展开，与 M 行的 4 位不同口径）；`; skip_ref` = 这次访问触发了 `difftest_skip_ref()`；只有设备表里标了 ascii 的设备附 `byte='c'`。

**E 行**：与 I/M/D 写进**同一个环**（同一时间线）——崩溃现场的价值就在"指令 + 访存 + 事件"的先后关系，而不是按类型分文件。

### 2.3 口径（看数字前先记住三条）

1. `inst_nr`：`I` 行是**已退休**条数；`M`/`D` 行取 `inst_nr + 1`（总线握手发生在该指令退休之前）→ 同一条指令的 `I` 行与 `M` 行能对上。`E` 行取当前值。
2. `M`/`D` 行的 pc/inst 取**事件当拍**，不是退休拍：npc 实测与退休指令只在复位窗口的前 4 次取指上不同，数据访问完全一致。
3. **SoC 上不会出现 M/D 行**（DRAM 与外设都在 RTL 内，宿主没有 tap）→ 要硬件侧事实只能上波形（§6）。

## 3. 环文件与生命周期

### 3.1 布局（纯文本：没有一个二进制字段，也没有一个 NUL 字节）

```
offset 0   : header 448 B = 注释行 192 B + 计数行 64 B + 列名行 192 B
offset 448 : entry[0..N-1]，每条 192 B = 191 字符（空格补齐）+ '\n'
```

- 尺寸 = `448 + TRACE_RING × 192`：默认 1024 条 → **197056 B（≈192 KB）**；文件永远 `TRACE_RING + 3` 行。
- 头三行（SoC 实测）：

```
#SIMTRACE v2 ring=1024 kinds=DE isa=riscv32e plat=SoC build=Oct 16 2026 19:23:43 prog=char-test args=ring=1024
count=00000000000000000001 next=00000000000000000001
# cycle      inst_nr    pc       inst     body                      note
E 0000215939 0000000014 00000000 00008067 watchdog: no instruction committed in the last 200000 cycles
```

| 头行 | 内容 |
|---|---|
| 注释行 | `ring=` 容量 / `kinds=` 实际记录的类别 / `isa` `plat` `build` `prog` `args` —— 字段名可 `grep` |
| 计数行 | `count=` 累计写过多少条（**数条数看这个**）/ `next=` 环形写指针 |
| 列名行 | 与记录行列逐字符对齐（§2.1），`#` 落在 kind 列 → 自身仍是注释，`grep -c '^I '` 不受影响 |

- **为什么 mmap**：崩溃（SIGSEGV / `kill -9`）不需要任何 atexit/信号钩子，内核会把脏页回写 → 磁盘上永远是"最后 N 条"。
- "先写 entry、再更新计数行"：崩溃最多丢正在写的那一条。

### 3.2 dump 的三条路径（都是同一份格式）

| 触发 | 入口 | 形态 |
|---|---|---|
| 看门狗命中（`STALL=`/`CYCLES=`） | `print_watchdog_state` → `report_diagnostics` | `---- trace (last N) ----` + 列名行 + 记录 + `---- end of trace ----`，随后寄存器快照并退出 |
| BAD TRAP（致命 trap / 非 0 退出码） | `print_trap_state`（`state != 0` 时记一条 `E … BAD TRAP exit code=N`） | 同上（`state == 0` 只打 `HIT A GOOD TRAP`，不 dump） |
| 正常结束 | `TRACE_DUMP=1` | 同上 |

- 事件行是最后写进环的 → 在 dump 里就是**末行**（实测：看门狗场景末行 = `E ··· watchdog: ···`）。

### 3.3 命名与路径

- 文件名 `<isa>-<plat 小写>-<prog>.trace`，默认落在 `$(BUILD_DIR)`（编译期注入的 `SIM_BIN_DIR`）：
  例 `build/SoC-noperf-dtrace/riscv32e-soc-char-test.trace` —— **文件名里是小写 `soc`，文件头里是 `plat=SoC`**。
- `prog` = 镜像名去目录/扩展名，**并去掉结尾的 `-<isa>-<platform>`**（`fceux-riscv32e-SoC.bin` → `fceux`）；没给镜像用 `builtin`。
- 优先级：`TRACE_FILE=` 参数 > 环境变量 `TRACE_FILE` > `SIM_BIN_DIR` > `/proc/self/exe` 兜底。

## 4. 参数总表

**编译期**（`include/BuildConfig.h` + `Makefile`；进 `BUILD_VARIANT` 目录名，换开关就等于换一套产物）：

| 开关 | 默认 | 作用 |
|---|---|---|
| `ITRACE=1` `MTRACE=1` `DTRACE=1` `FTRACE=1` | 0 | 把对应 kind 编进来（`SIM_ITRACE` / `SIM_MTRACE` / `SIM_DTRACE` / `SIM_FTRACE`）；`E` 随任一 kind 自动可用（没有"只编 E"） |
| `TRACE=1` | 0 | 编波形支持（`SIM_WAVE`）与 `VCD=`/`WAVE_*` |
| `TRACE_RING=<n>` | 1024 | 环容量（条）；≠1024 时目录名多一段 `-ringN` |
| `PERF=1` | 0 | RTL perf 计数（与 trace 无关，见 [Perf_design.md](Perf_design.md)） |

**运行期**（位置参数 `KEY=value`，**排在镜像路径之前**；与 `--help` 逐项一致）：

| 参数 | 默认 | 作用 |
|---|---|---|
| `TRACE_FILE=<path>` | `$(BUILD_DIR)/<isa>-<plat 小写>-<prog>.trace` | 覆盖落盘路径（也认同名环境变量） |
| `TRACE_KINDS=<IMDEF>` | 全部已编译 kind | 只记这些类别（非法字母当场报错） |
| `TRACE_FROM_CYCLE=<n>` / `TRACE_TO_CYCLE=<n>` | 0 / 无上界 | 周期窗口（闭区间）；`from > to` 报错 |
| `TRACE_FROM_INST=<n>` / `TRACE_TO_INST=<n>` | 0 / 无上界 | 同上，按退休指令计 |
| `TRACE_PC=<lo>-<hi>` | 全空间 | 丢弃 pc 落在区间外的记录（十六进制，可带 `0x`） |
| `TRACE_ADDR=<lo>-<hi>` | 全空间 | 丢弃 M/D 行中地址落在区间外的记录 |
| `TRACE_STDOUT=0\|1` | 0 | 逐条回显到 stdout（含 `ITRACE=1` 的历史行格式，见 §7） |
| `TRACE_DUMP=0\|1` | 0 | 正常退出时 dump 环（§3.2） |
| `WAVE_SLICE=<cycles>` | 0（关） | FST 每 N 拍换片（§6） |
| `WAVE_KEEP=<k>` | 4 | 只保留最近 k 片（`0` 报错） |

- 过滤判在**格式化之前**（性能与噪声一起解决）；参数校验是"严格报错"风格：非法值 → `ERROR:` + usage + `exit(1)`，不静默按默认跑。
- 只在显式给过 `TRACE_*`/`WAVE_*` 时回显一行摘要（`[trace] kinds=… ring=… file=… stdout=… dump=…`）。

## 5. 设备表（DeviceMap）

`src/device/devicemap.cpp` 的 `kDevices[]`；D 行里的 `Dev#<idx>` 就是**表行号**（跨进程稳定）：

| idx | name | base | size | kind |
|---|---|---|---|---|
| 0 | clint | 0x02000000 | 0x10000 | MMIO |
| 1 | uart | 0x10000000 | 0x8 | MMIO（ascii，附 `byte='c'`） |
| 2 | spi | 0x10001000 | 0x8 | MMIO |
| 3 | gpio | 0x10002000 | 0x10 | MMIO |
| 4 | ps2 | 0x10011000 | 0x10 | MMIO |
| 5 | mrom | 0x20000000 | 0x1000 | ROM |
| 6 | vga | 0x21000000 | 0x200000 | MMIO |
| 7 | flash | 0x30000000 | 0x10000000 | ROM |
| 8 | sram | 0x0f000000 | 0x2000 | RAM |
| 9 | psram | 0x80000000 | 0x400000 | RAM |
| 10 | sdram | 0xa0000000 | 0x8000000 | RAM |

- 区间互不重叠（clint 从 `0x02000000` 起算），`device_lookup()` 取**首个命中**；未登记地址 → D 行的设备列留空，只打裸地址。
- 三个用途：① D 行的 `Dev#idx name@base`；② 将来"MMIO 自动 `skip_ref`"的判定依据；③ 看 M 行时区分"设备访存"与"内存访存"。
- 脚本里**按名字匹配**，别写死 idx（表顺序是实现细节）。

## 6. 波形（WaveTrace）

Verilator 不能回溯，但可以只留"崩溃前一段"：

```bash
$BIN VCD=/tmp/k.fst WAVE_SLICE=100000 WAVE_KEEP=4 CYCLES=2000000 --batch img.bin
# 结束时只留下最近 4 片：/tmp/k_catNNNN.fst（每片 10 万拍，序号大的更新）
```

| 事项 | 说明 |
|---|---|
| 前提 | 必须 `TRACE=1` 编译（否则 `VCD=`/`WAVE_*` 只被解析、不产生动作） |
| 文件名 | 参数 `VCD=<file>` > 环境变量 `VCD_FILE`；`make run` 会自动带上 `VCD_FILE`（默认：有镜像时 `<镜像名>.fst`，否则 `$(BUILD_DIR)/$(TOP).fst`） |
| 命名 | 从第一片就整齐 `<stem>_cat0000.fst`、`_cat0001.fst`…；旧片按同一规则删除 |
| 可独立打开 | 每片 `fullDump`，自带完整初值 |
| 崩溃安全 | `--autoflush` 已开 → 当前片尾部不丢 |
| 与环无关 | 分片只作用于波形；日志环一直保留最后 N 条，不需要波形在场 |
| 序号 | 名字是 `<stem>_cat%04d.fst`（最小 4 位；跑到 5 位数也不冲突，无上限、无回绕） |
| 实现位置 | 平台适配器 `src/platform/{npc,SoC}.cpp` 各一份 `wave_slice_step()`（Verilator 类型只在适配器里出现） |

- 零常驻成本的替代：崩溃时拿到崩溃周期 T，用 `CYCLES=T±window` 重跑只 dump 一小段（npc 确定性，同镜像必然复现）。

## 7. 边界、盲区与坑

| 项 | 说明 |
|---|---|
| 编译进来的 kind 之外不给 | `TRACE_KINDS=M` 但没 `MTRACE=1` → 一条都没有；看摘要行的 `kinds=` 就能确认编了什么 |
| 默认不刷屏 | `TRACE_STDOUT=0`，**也管** `ITRACE=1` 的历史回显；要旧行为显式 `TRACE_STDOUT=1` |
| stdout 会交错 | `TRACE_STDOUT=1` 时程序自己的 `putchar` 与 trace 行会接在同一行 → 数条数看 `count=`/`grep -c`，别数 stdout 行数 |
| SoC 盲区 | 没有 M/D 行（DRAM 与外设都在 RTL 内，宿主无 tap，待 T5）；`sdb` 的 `x`/`*addr` 只读主机侧镜像 `0x80000000` 与 MROM，**读不到 MMIO** |
| 调试点会进环 | sdb 的 `x`/`p`/`*addr` 记成 `M … mode=DBG`，属调试噪声，分析前先剔掉 |
| 环容量会绕回 | 超过 `TRACE_RING` 条后旧记录被覆盖（这正是"最后 N 条"的语义；dummy 实测 `count=1721`、ring=1024 → 实际只剩最后 1024 条，`next=` 指向最旧那条）；要更早的记录就把窗口参数收窄或加大 `TRACE_RING` |
| `make … sim` 会自动提交 | 见 §1.1：构建时用产物绝对路径当目标，别用 `sim` 目标（它会触发 ysyx tracer 提交） |
| 不做的事 | 不记空拍、不按类别分文件、kind 不新增 `S`（系统调用）、环里不放二进制字段、`dump()` 不重复打印同一段 |

**扩展一个新 kind / 新的记录点**：在**发生点**直接调 `cpu.get_tracer().record()`（或 `trace_event()`）：每拍语义（提交拍）才用 `CommitObserver`；引擎不认识平台，平台（DPI 外壳）不认识引擎，引擎里不出现 `#if SIM_*TRACE`。
