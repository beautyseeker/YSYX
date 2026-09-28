# simenv —— NPC / SoC 的 RTL 仿真环境

`simenv` 把 Verilator 生成的 RTL C++ 模型包成一个**能调试的仿真器**：推时钟、每拍采快照、装载镜像、
跑 sdb / 差分测试（difftest）/ 监视点 / 看门狗。**行为的唯一真相源是 RTL**，本目录只做"胶水 + 调试设施"。

- 规模：约 3.5k 行 C++（`find simenv -name '*.cpp' -o -name '*.hpp' | xargs wc -l`）。
- 平台：`riscv32e-npc`（Verilator 顶层 `TopMiniRV`）与 `riscv32e-SoC`（顶层 `ysyxSoCFull` + nvboard）。
- 构建入口是 [`npc/Makefile`](../npc/Makefile)（`simenv` 自己没有 Makefile：源码按目录全量编译，只有当前平台的适配器进列表）。

## 文档地图

| 文档 | 用途 |
|---|---|
| **本文件** | 快速开始：怎么编、怎么跑、开关怎么拨、怎么验证 |
| [**DESIGN.md**](DESIGN.md) | **设计与接口说明书（推荐先读）**：设计意图、分层、接口契约、每拍时序、源码速查表、扩展指南、踩坑点 |
| [docs/refactor-history.md](docs/refactor-history.md) | 重构档案：症状取证、S0–S4 逐阶段验收证据、对拍脚本的坑（历史资料，非入门） |

## 目录结构

```
simenv/
├── README.md                 # 本文件：快速开始
├── DESIGN.md                 # 设计与接口说明书
├── docs/refactor-history.md  # 重构档案（历史）
├── include/                  # 对外接口头
│   ├── Simlator.hpp          #   引擎类（对外主接口）
│   ├── core/                 #   Config.hpp / IDut.hpp / Observer.hpp  ← 三份契约
│   ├── monitor/itrace.hpp    #   ITRACE 的私有类型（指令环）
│   ├── simconfig.h           #   编译期开关的唯一真相源（显式 0/1）
│   └── common.h isa.h npc.h sdb.h monitor.h dut_top.h
├── src/                      # 实现（core / cpu / memory / device / monitor / platform / utils）
│   ├── NPC.cpp               #   引擎实现（主循环 / 统计 / 复位 / 单例）
│   ├── platform/{npc,SoC}.cpp#   两个平台的 IDut 适配器（文件名 = Makefile 的 $(PLATFORM)）
│   └── core/observers.cpp    #   观察者装配点（全工程唯一知道功能开关的地方）
├── sim_main.cpp              # main：装配 DUT + 引擎，进 monitor
└── tests/run_smoke.sh        # 冒烟回归脚本
```

## 快速开始

```bash
# 1) 编译（默认开关；目标名就是 $(SIM_BIN)）
make -C npc ARCH=riscv32e-npc build/npc/sim_TopMiniRV     # -> npc/build/npc/sim_TopMiniRV
make -C npc ARCH=riscv32e-SoC build/SoC/sim_ysyxSoCFull   # -> npc/build/SoC/sim_ysyxSoCFull

# 2) 直接跑镜像（--batch 关闭交互式 sdb）
./npc/build/npc/sim_TopMiniRV --batch /abs/path/to/xxx-riscv32e-npc.bin

# 3) 或者让 AM 帮我们编程序、跑仿真（在 am-kernels / abstract-machine 目录下）
#    ⚠️ 它内部是 `make -C npc … sim` → 会触发 ysyx tracer 自动提交；开发/重构期间请用上面两条
make ARCH=riscv32e-npc run

# 4) 冒烟回归（双平台 11 例 + 3 项结构检查）
bash simenv/tests/run_smoke.sh --build
```

判据：日志里出现 `HIT A GOOD TRAP!`；退出码非 0 表示 BAD TRAP（`-1` → 255）或看门狗超时（255）。

> ⚠️ **不要用 `make -C npc ... sim`**：那个目标会触发 ysyx tracer 自动提交（`.git_commit` 会切到 `tracer-ysyx` 分支提交再切回）。
> 重构/开发期间一律用上面的 `$(SIM_BIN)` 显式目标 + 手工执行。

### 编译期开关（`make XXX=1`）

开关的唯一真相源是 [`include/simconfig.h`](include/simconfig.h)（**每个都显式定义 0/1**，代码用 `#if SIM_XXX`，配 `-Wundef` 兜底）；
`npc/Makefile` 只负责把 `make XXX=1` 翻译成 `-DSIM_XXX=1`，并把开关算进 `BUILD_DIR` 名字（`build/npc-itrace-wp/…`），所以切换开关**不会误用旧 `.o`**。

| 开关 | 默认 | 作用 |
|---|---|---|
| `TRACE=1` | 0 | dump VCD 波形（`VCD=`/`VCD_FILE` 指定路径；磁盘会迅速变大） |
| `PERF=0` | 1 | 关闭 RTL 性能计数器（结束时写 `PERF_FILE`） |
| `ITRACE=1` | 0 | 指令 trace + 16 条指令环缓冲（看门狗/异常报告时 dump） |
| `MTRACE=1` / `DTRACE=1` / `FTRACE=1` | 0 | 访存 / 设备 / 函数 trace（后两者目前只有宏与占位） |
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
  +xxx=yyy           透传给 RTL 的 $value$plusargs（如 +mem_latency=8）
```

**认不出来的参数一律报错退出**（usage + 退出码 1）——拼错开关名不会静默按默认值跑。
参数解析只有一处实现：[`src/core/config.cpp`](src/core/config.cpp)（`Config::parse`）。

## 验证

```bash
bash simenv/tests/run_smoke.sh                    # 只跑（要求二进制已存在）          → PASS=13
bash simenv/tests/run_smoke.sh --build            # 先双平台重编再跑（含 T6 新鲜度）  → PASS=14
bash simenv/tests/run_smoke.sh --no-nemu-config   # 移走 nemu 的 autoconf.h 后全新编译（T1 宏解耦验收）
SMOKE_SLOW=1 bash simenv/tests/run_smoke.sh       # 再追加 SoC 的 amtest（很慢，~15 min）
```

- 冒烟覆盖：npc 6 例 + SoC 5 例（cpu-tests）× 判据 `HIT A GOOD TRAP!`，外加结构检查 ——
  **T2**（源码里不再有被当宏用的 NEMU `CONFIG_*`）、**T7**（引擎里没有每拍功能代码 + 四个观察者工厂齐全）、
  **T6**（二进制确实比源码新，仅 `--build` 时）、**T1**（无 `nemu/include/generated/autoconf.h` 也能全新编译，仅 `--no-nemu-config` 时）。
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

## 三条红线（改代码前先看）

1. **引擎不认识平台与功能**：`src/core/`、`src/NPC.cpp` 里不许出现 Verilator 类型、层次化信号路径、`#if SIM_<功能>`（编译期开关只允许出现在 `src/platform/*`、各功能自己的实现文件、`src/core/observers.cpp`）。
2. **接口只放"事实来源"，不放"流程"**：DUT 信号 / 镜像 / 时钟推进属于 `IDut`；`execute`、看门狗、统计、退出流程属于引擎策略，所有平台共用同一份实现。
3. **一次只改一件事**：阶段内不做顺手重构之外的事（特例：顺手修同族的预存在 bug，并在提交信息与档案里写清）。
