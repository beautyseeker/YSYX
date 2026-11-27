# simenv —— NPC / SoC 的 RTL 仿真环境

`simenv` 把 Verilator 生成的 RTL C++ 模型包成一个**能调试的仿真器**：推时钟、每拍采快照、装载镜像、
跑 sdb / 差分测试（difftest）/ 监视点 / 看门狗。**行为的唯一真相源是 RTL**，本目录只做"胶水 + 调试设施"。

- 规模：约 3.5k 行 C++（`find simenv -name '*.cpp' -o -name '*.hpp' | xargs wc -l`）。
- 平台：`riscv32e-npc`（Verilator 顶层 `TopNPC`）与 `riscv32e-SoC`（顶层 `ysyxSoCFull` + nvboard）。
- 构建入口是 [`simenv/Makefile`](Makefile)（`simenv` 的源码按目录全量编译，只有当前平台的适配器进列表）。

## 文档地图

| 文档 | 用途 |
|---|---|
| **本文件** | 快速开始：怎么编、怎么跑、开关怎么拨、怎么验证 |
| [**DESIGN.md**](DESIGN.md) | **设计与接口说明书（推荐先读）**：设计意图、分层、接口契约、每拍时序、源码速查表、扩展指南、踩坑点 |
| [docs/DIFFTEST.md](docs/DIFFTEST.md) | 差分测试说明书：两层开关、参考库怎么编（PIE / `-lSDL2` 陷阱）、ABI、启动对齐、逐拍比对时序、已知阻塞与排障清单 |
| [docs/refactor-history.md](docs/refactor-history.md) | 重构档案：症状取证、S0–S4 逐阶段验收证据、对拍脚本的坑（历史资料，非入门） |
| [docs/Trace_guide.md](docs/Trace_guide.md) | **Trace 使用说明（唯一权威）**：I/M/D/E/F 记录格式、mmap 环形落盘与命名、参数总表、设备表、波形分片、边界与坑（旧 `Trace_design.md` 已缩成指针页） |
| [docs/Perf_design.md](docs/Perf_design.md) | Perf 设计（**P0/P1/P2 已落地**）：采集留 RTL / 派生·报告·校验进 C++ 的分层、`perf_flat` 扁平 ABI（v2 含延迟直方图）、`Perf` 类与描述符表、报告/JSON/ROI/退出码契约、实施顺序 P0–P2 与验收判据 |
| [docs/Perf_record.md](docs/Perf_record.md) | `make -C npc perf`：固定基准、性能记录表和统计口径 |

## 目录结构

```
simenv/
├── README.md                 # 本文件：快速开始
├── DESIGN.md                 # 设计与接口说明书
├── docs/DIFFTEST.md          # 差分测试说明书
├── docs/refactor-history.md  # 重构档案（历史）
├── docs/Trace_guide.md       # Trace 使用说明（唯一权威）
├── docs/Trace_design.md      # Trace 设计（指针页 → Trace_guide.md）
├── docs/Perf_design.md       # Perf 设计（P0/P1/P2 已落地）
├── include/                  # 对外接口头
│   ├── Simlator.hpp          #   引擎类（对外主接口）
│   ├── core/                 #   Config.hpp / IDut.hpp / Observer.hpp / Trace.hpp / DeviceMap.hpp ← 五份契约
│   ├── simconfig.h           #   编译期开关的唯一真相源（显式 0/1）
│   └── common.h isa.h npc.h sdb.h monitor.h dut_top.h
├── src/                      # 实现（core / cpu / memory / device / monitor / platform / utils）
│   ├── Simulator.cpp         #   引擎实现（主循环 / 统计 / 复位 / 单例）
│   ├── core/trace.cpp        #   统一 trace 环（mmap 环形落盘、过滤、E 行、I/M/D/E 共用一个环）
│   ├── monitor/{itrace,mtrace,dtrace}.cpp  # I / M / D 三类记录（M/D 由 DPI 事件触发）
│   ├── device/devicemap.cpp  #   设备/存储地址表（D 行与将来的 skip 判定共用）
│   ├── platform/{npc,SoC}.cpp#   两个平台的 IDut 适配器（文件名 = Makefile 的 $(PLATFORM)）
│   └── core/observers.cpp    #   观察者装配点（全工程唯一知道功能开关的地方）
├── sim_main.cpp              # main：装配 DUT + 引擎，进 monitor
└── tests/run_smoke.sh        # 冒烟回归脚本
```

## 快速开始

```bash
# 1) 编译（性能计数器默认**关**：要报告得显式 PERF=1；⚠️ 目标名要写成绝对路径——Makefile 里
#    SIM_BIN 是绝对路径，相对写法 `make … build/npc/sim_TopNPC` 会因为"目标对不上"而静默"无需做任何事"）
make -C simenv ARCH=riscv32e-npc PERF=1 "$PWD/simenv/build/npc/sim_TopNPC"      # -> simenv/build/npc/sim_TopNPC
make -C simenv ARCH=riscv32e-SoC PERF=1 "$PWD/simenv/build/SoC/sim_ysyxSoCFull" # -> simenv/build/SoC/sim_ysyxSoCFull
# PERF=0（默认）时产物落在 build/npc-noperf/…，两套目标互不干扰

# 2) 直接跑镜像（--batch 关闭交互式 sdb）
./simenv/build/npc/sim_TopNPC --batch /abs/path/to/xxx-riscv32e-npc.bin

# 3) 或者让 AM 帮我们编程序、跑仿真（在 am-kernels / abstract-machine 目录下）
#    ⚠️ 它内部是 `make -C $(SIM_HOME) … sim` → 会触发 ysyx tracer 自动提交；开发/重构期间请用上面两条
make ARCH=riscv32e-npc run

# 4) 冒烟回归（双平台 11 例 + 4 项结构检查）
bash simenv/tests/run_smoke.sh --build
```

判据：日志里出现 `HIT A GOOD TRAP!`；退出码非 0 表示 BAD TRAP（`-1` → 255）或看门狗超时（255）。

> ⚠️ **不要用 `make -C simenv ... sim`**：那个目标会触发 ysyx tracer 自动提交（`.git_commit` 会切到 `tracer-ysyx` 分支提交再切回）。
> 重构/开发期间一律用上面的 `$(SIM_BIN)` 显式目标 + 手工执行。

### 编译期开关（`make XXX=1`）

开关的唯一真相源是 [`include/simconfig.h`](include/simconfig.h)（**每个都显式定义 0/1**，代码用 `#if SIM_XXX`，配 `-Wundef` 兜底）；
`simenv/Makefile` 只负责把 `make XXX=1` 翻译成 `-DSIM_XXX=1`，并把开关算进 `BUILD_DIR` 名字（`build/npc-itrace-wp/…`），所以切换开关**不会误用旧 `.o`**。

| 开关 | 默认 | 作用 |
|---|---|---|
| `TRACE=1` | 0 | dump VCD 波形（`VCD=`/`VCD_FILE` 指定路径；磁盘会迅速变大） |
| `PERF=0` | 1 | 关闭 RTL 性能计数器（结束时写 `PERF_FILE`） |
| `ITRACE=1` | 0 | 指令 trace：每退休拍一行 stdout（**S4 起的逐字节基线**）+ 该行同时进统一 trace 环 |
| `MTRACE=1` / `DTRACE=1` | 0 | 访存 / 设备 trace（T2/T3 已实现：npc 的 DPI 访存与 UART 写口 → 统一 trace 环的 `M`/`D` 行） |
| `FTRACE=1` | 0 | 函数 trace（仍是占位，T5 做） |
| `TRACE_RING=<n>` | 1024 | 统一 trace 环容量（记录条数；文件 = 256 + n×192 B）。**不是 1024 时产物目录名带 `-ring<n>`** |
| `DIFFTEST=1` | 0 | 与参考实现（`--diff=REF_SO`，如 NEMU）逐指令差分测试 |
| `WATCHPOINT=1` | 0 | sdb 监视点每拍（退休拍）扫描 |
| `EXPR_TEST=1` | 0 | 表达式求值随机自测 |
| `RT_CHECK=0` | 1 | 关掉运行期自检（非法访存 len 直接 `assert`） |

### 运行期参数

```
<SIM_BIN> [OPTION...] IMAGE
  IMAGE              镜像路径（相对/绝对都收；第一个非选项参数）
  -b, --batch        批处理模式（不进入交互式 sdb）
  -l, --log=FILE     日志文件（当前实现为占位）
  -d, --diff=REF_SO  差分测试的参考实现 .so（需 DIFFTEST=1）
  -p, --port=PORT    差分测试端口（默认 1234）
  -e, --elf=FILE     ELF 文件（为将来的 FTRACE 预留）
  CYCLES=<n>         看门狗：总周期上限（0 = 不限）
  STALL=<n>          看门狗：连续无退休指令拍数上限（0 = 关，默认 200000）
  VCD=<file>         波形文件（仅 TRACE=1 时有效；覆盖环境变量 VCD_FILE）
  TRACE_FILE=<path>  统一 trace 环的落盘路径（默认 <BUILD_DIR>/<isa>-<platform>-<prog>.trace；
                     环境变量 TRACE_FILE 是等价写法）
  TRACE_KINDS=<IMDE> 只记这些类别（默认 = 编译进来的全部）
  TRACE_FROM_CYCLE=<n> / TRACE_FROM_INST=<n>
                     丢弃起点之前的记录（默认 0 = 全收）
  TRACE_PC=<lo>-<hi> 只记 pc 落在区间内的记录（十六进制；写一个地址 = 只匹配它）
  TRACE_ADDR=<lo>-<hi>
                     只对 M/D 行生效的访存地址过滤
  TRACE_STDOUT=0|1   逐条刷屏（默认 0；与程序自身的 stdout 会交错）
  TRACE_DUMP=0|1     正常结束时 dump 环到 stdout（默认 0）
  WAVE_SLICE=<cycles> 波形滚动分片：每 N 拍换一片 <file>_catNNNN.vcd（0 = 单文件，默认）
  WAVE_KEEP=<k>      只保留最近 k 片（默认 4）
  PERF_DETAIL=0|1|2  性能报告详略：总览 5 行 / 分模块（默认，零行省略）/ 再打出零行 + `raw counters` 段 87 字（ABI 漂移核查用）
  PERF_JSON=0|1      额外落盘 JSON（`<PERF_FILE>.json`；无 PERF_FILE 时走 stdout），默认 0
  PERF_SNAP=<cycles> ROI 快照间隔：每 N 拍采一次 → JSON 的 "series" 给逐窗增量（0 = 只在结束时采一次，默认）
  PERF_CHECK_EXIT=0|1 恒等式校验失败时以非 0 退出（默认 0 = 只告警、不改变退出码）
  +xxx=yyy           透传给 RTL 的 $value$plusargs（如 +mem_latency=8）
```

> `PERF_FILE` 是**环境变量**（不是程序参数）：给了就写文件并同时回显 stdout + `perf report saved to <path>`；
> 不给则报告只走 stdout。其余 `PERF_*` 都是程序参数，且要写在镜像路径**之前**（解析只有一处：`src/core/config.cpp`）。

**认不出来的参数一律报错退出**（usage + 退出码 1）——拼错开关名不会静默按默认值跑。
参数解析只有一处实现：[`src/core/config.cpp`](src/core/config.cpp)（`Config::parse`），
`TRACE_*`/`WAVE_*` 的结果收在 [`include/core/Config.hpp`](include/core/Config.hpp) 的 `TraceConfig` 里。

trace 产物（I/M/D/E 行、`TRACE_*` 参数、设备表、波形与全部坑）见 **[docs/Trace_guide.md](docs/Trace_guide.md)**（唯一权威）；
落盘的 `<isa>-<platform>-<prog>.trace` 是**纯文本**（头两行注释/计数 + 每条记录一整行、定宽 192 B），
**不需要任何脚本**就能看：编辑器里直接打开、搜、过滤，或者：

```bash
head -3 <file>                                             # 好几行头处：注释行 / 计数行 count= / 列名行（Trace_guide §3.1）
grep -c '^I ' <file>                                       # 数条数（别用 wc -l：它恒为 TRACE_RING+3，见 Trace_guide §1.3）
grep -n '^E ' <file>                                       # 只看事件行（看门狗 / BAD TRAP / difftest 失配…）
sort -n -k2 <file> | tail -20                              # 环绕过一圈后，按 cycle 列恢复时间序
```

崩溃现场怎么用：
```bash
# 看门狗/异常退出时会自动把"最后 N 条"打到 stdout（I/M/D/E 交错）；要正常结束也看就用 TRACE_DUMP=1
make -C simenv ARCH=riscv32e-npc MTRACE=1 DTRACE=1 "$PWD/simenv/build/npc-mtrace-dtrace/sim_TopNPC"
./simenv/build/npc-mtrace-dtrace/sim_TopNPC --batch TRACE_KINDS=M TRACE_ADDR=80009000-80009fff <镜像>
# 波形分片：只留最近 4 片，崩溃时"最后一段波形"= 最后一个 <VCD 去扩展名>_catNNNN.fst（Trace_guide §6）
make -C simenv ARCH=riscv32e-npc TRACE=1 "$PWD/simenv/build/npc-trace/sim_TopNPC"
./simenv/build/npc-trace/sim_TopNPC --batch WAVE_SLICE=100000 WAVE_KEEP=4 VCD=/tmp/w.vcd <镜像>
```

性能报告（P0/P1/P2 已落地；口径与字段契约见 [docs/Perf_design.md](docs/Perf_design.md) §6，直方图桶语义见 `npc/vsrc/core/perf_pkg.sv` 的 HIST 段）：

```bash
IMG=am-kernels/tests/cpu-tests/build/dummy-riscv32e-npc.bin
# 1) 文本报告：PERF_FILE 是环境变量（文件一份 + stdout 一份），不给就只走 stdout
PERF_FILE=/tmp/d.perf ./simenv/build/npc/sim_TopNPC --batch "$IMG"
# 2) 机器可读：JSON 里 counters 带 hist_* 直方图；ROI 的 series 是"相对上一窗的增量"（画 CPI 曲线用）
PERF_FILE=/tmp/d.perf ./simenv/build/npc/sim_TopNPC --batch PERF_JSON=1 PERF_SNAP=250 "$IMG"
python3 -m json.tool /tmp/d.perf.json | head -20
# 3) CI：任一恒等式 FAIL 就让进程非 0（冒烟 T8 就是这么判的）；PERF_DETAIL=2 还能逐计数器核对 ABI
./simenv/build/npc/sim_TopNPC --batch PERF_CHECK_EXIT=1 PERF_DETAIL=2 "$IMG" || echo "perf check failed"
```

## 验证

```bash
bash simenv/tests/run_smoke.sh                    # 只跑（要求二进制已存在）          → PASS=14
bash simenv/tests/run_smoke.sh --build            # 先双平台重编再跑（含 T6 新鲜度）  → PASS=15
bash simenv/tests/run_smoke.sh --no-nemu-config   # 移走 nemu 的 autoconf.h 后全新编译（T1 宏解耦验收）
SMOKE_SLOW=1 bash simenv/tests/run_smoke.sh       # 再追加 SoC 的 amtest（很慢，~15 min）
```

> `--build` 传的 `PERF=1` 不能省：被测二进制就是 `build/npc`、`build/SoC`（PERF=1 的产物目录）；
> Makefile 里的目标名是**绝对路径**，而 `make ... build/npc/sim_TopNPC` 这种相对写法会静默"无需做任何事"。

- 冒烟覆盖：npc 6 例 + SoC 5 例（cpu-tests）× 判据 `HIT A GOOD TRAP!`，外加结构检查 ——
  **T2**（源码里不再有被当宏用的 NEMU `CONFIG_*`）、**T7**（引擎里没有每拍功能代码 + 五个观察者工厂齐全）、
  **T8**（性能报告的文本/JSON/退出码契约：14 条恒等式全 PASS、JSON 能解析且键齐、`PERF_SNAP=0` 无 `series`、
  `PERF_CHECK_EXIT=1` 且全 PASS → rc=0）、**T6**（二进制确实比源码新，仅 `--build` 时）、
  **T1**（无 `nemu/include/generated/autoconf.h` 也能全新编译，仅 `--no-nemu-config` 时）。
- **改结构的等价性证据用「逐用例对拍」**：重构前后各跑同一组镜像，把 stdout 归一化（只抹掉 ANSI 色码、`Log` 前缀、堆地址、`Build time`、perf 路径）后 diff，**其余必须逐字节一致**。方法与踩过的坑见 [docs/refactor-history.md](docs/refactor-history.md) §8。
- **跑冒烟的节奏**：只在**阶段收尾**跑一次完整回归；阶段内的小步改动编译过就继续写，定位问题用最小复现（单条镜像直接跑二进制）。

## 阶段进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| S0 | 纯搬家 `npc/sim/miniRV/` → `simenv/`（零逻辑改动） | ✅ |
| S1 | 与 NEMU 的 Kconfig 宏彻底解耦：`CONFIG_*` → `SIM_*`，`simconfig.h` 成为开关唯一真相源 | ✅ |
| S2 | DUT 边界：`core/IDut.hpp` + `src/platform/*` 适配器，引擎只经 `IDut` 认识被测设计 | ✅ |
| S3 | 观察者化：difftest / 监视点 / ITRACE / 看门狗搬出主循环，引擎零功能开关 | ✅ |
| S4 | 风格与接口清理：`Config` 单点解析并严格报错、值语义 + `unique_ptr` 所有权、单例收敛 | ✅ |
| S5 | 看门狗「复位自愈 + 程序喂狗」（复用 `on_reset()` 与 `IDut::reset_sequence()`） | 计划中 |
| T1 | Trace 基础设施：统一 `Tracer`（一个 mmap 环形文件、I/M/D/E 共用）+ 删除旧 ITRACE 私有环 | ✅ 见 [docs/refactor-history.md](docs/refactor-history.md) §9 |
| T2 | MTRACE（npc DPI 访存）+ `E` 事件（看门狗 / 监视点 / BAD TRAP / difftest 失配 / 致命 MMIO） | ✅ 见 [docs/refactor-history.md](docs/refactor-history.md) §9–§13 |
| T3 | DTRACE（设备表 `DeviceMap`）+ 运行期过滤参数（`TRACE_KINDS/FROM_*/PC/ADDR/STDOUT/DUMP`） | ✅ 同上 |
| T4 | WaveTrace 滚动分片（`WAVE_SLICE`/`WAVE_KEEP`，只留最近 k 片） | ✅ 同上 |
| T5 | FTRACE（ELF 符号）+（可选）SoC 的 MTRACE tap | 计划中 |
| P0 | Perf 分层重构第 0 步：RTL 采集改 `perf_ctr` + `perf_flat` 扁平 ABI，报告/派生/校验搬进 C++ `Perf`（输出逐字节不变，`final` 块与跨模块引用删净） | ✅ 见 [docs/Perf_design.md](docs/Perf_design.md) §11 |
| P1 | Perf 数据驱动：描述符报告 + `PERF_DETAIL` / JSON（`PERF_JSON`）/ `PerfObserver` / `PERF_CHECK_EXIT` + 冒烟 T8；文本一次**显式重基线**（同一镜像数值逐位不变） | ✅ 见 [docs/Perf_design.md](docs/Perf_design.md) §11 P1 |
| P2 | Perf 增值：ROI 快照（`PERF_SNAP` → JSON `series` 逐窗增量）+ 延迟直方图（ABI v2，IFU/LSU 各 8 桶，校验 13/14）；绘图脚本 P2.3 未做 | ✅（P2.1/P2.2）见 [docs/Perf_design.md](docs/Perf_design.md) §11 P2 |

Cache DSE / 性能 DiffTest：参见 [cachesim 使用说明](../npc/cachesim/README.md)。
`ICACHE_TRACE=<path>` 导出完整取指请求 PC，`PERF_JSON=1` 导出可供对比的性能计数器。

## 三条红线（改代码前先看）

1. **引擎不认识平台与功能**：`src/core/`、`src/Simulator.cpp` 里不许出现 Verilator 类型、层次化信号路径、`#if SIM_<功能>`（编译期开关只允许出现在 `src/platform/*`、各功能自己的实现文件、`src/core/observers.cpp`；trace 的开关同样只在 `core/Trace.hpp` 与各观察者里读）。
2. **接口只放"事实来源"，不放"流程"**：DUT 信号 / 镜像 / 时钟推进属于 `IDut`；`execute`、看门狗、统计、退出流程属于引擎策略，所有平台共用同一份实现。
3. **一次只改一件事**：阶段内不做顺手重构之外的事（特例：顺手修同族的预存在 bug，并在提交信息与档案里写清）。
