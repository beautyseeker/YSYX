# cachesim：指令 Cache 设计空间探索

仅维护 valid、tag 和替换元数据，流式读取 PC，不存储指令数据，也不仿真 CPU/总线。
运行时内存与 Cache 行数有关，不随 trace 长度增长。无需 Verilator 即可运行。

## 构建和快速使用

在工作区根目录运行：

```sh
make -C npc/cachesim
make -C npc/cachesim test
npc/cachesim/build/cachesim --help
npc/cachesim/build/cachesim --lines 32 --ways 1 --block-size 4 program.pc
```

trace 为每行一个十六进制 RV32 PC，可有 `0x` 前缀、空行和 `#` 注释；支持 `-` 从标准输入读取。
地址必须 4 字节对齐，非法行立即报错并返回非零，不会悄悄跳过。它不直接接受带反汇编的 itrace 或 simenv 的环形 trace 文件。

默认参数严格对应 `npc/vsrc/core/ysyx_26020061.sv` 的实例：

| 参数 | 默认值 | 含义 |
| --- | --- | --- |
| `--block-size` | 4 | 对应 RTL `SIZE`，每行字节数 |
| `--lines` | 32 | 对应 RTL `LINES`，总行数，不是组数 |
| `--ways` | 1 | 对应 RTL `WAYS`；组数 = lines / ways |
| `--policy` | rr | 每组 Round-Robin，可选 lru |
| `--cacheable` | soc | 原有 0x2/0x3 地址窗口，加 SDRAM `[0xa0000000, 0xa8000000)`；可选 all |

优先填最低编号无效路；RR 指针仅在缺失回填后前进到实际 victim 的下一路，命中不改变指针。
旁路既不分配行，也不改变替换状态。支持直接映射、组相联和全相联；块大小至少为 4 且为 2 的幂，组数也必须为 2 的幂。

输出的 `inst_cnt = hit_cnt + miss_cnt + bypass_cnt`，缺失率分母为 `hit_cnt + miss_cnt`。
加 `--json` 输出机器可读结果。空 trace 的计数和缺失率均为 0。

## 三维设计空间扫描

`dse.py` 同时扫描 RTL 参数 `LINES`、`SIZE`、`WAYS`。输出中使用更明确的名字：

| 输出列 | RTL 参数 | 含义 |
| --- | --- | --- |
| `cache_lines` | `LINES` | Cache 总行数 |
| `cache_size` | `SIZE` | 每行字节数（块大小），不是总容量 |
| `ways` | `WAYS` | 相联度 |
| `capacity` | — | `cache_lines × cache_size`，仅数据容量 |

直接运行会构建 `microbench-riscv32e-SoC.bin`、写入 `mainargs=test`，用 NEMU SoC 模式生成 PC 序列，然后默认扫描 `cache_lines=8,16,32,64`、`cache_size=4,8,16,32`、`ways=1,2,4,8`：

```sh
make -C npc/cachesim dse
```

结果位于 `npc/cachesim/build/microbench-test/`：

- `dse.md`：每组行数/块大小下的最佳 ways 摘要，以及全部组合表；
- `dse.csv`：便于导入表格或绘图；
- `dse.json`：包含配置、原始计数和标定信息；
- `microbench-test.pc`、`nemu.log`：输入 trace 和基准运行日志。

重复扫描时可跳过构建和 NEMU 执行：

```sh
python3 npc/cachesim/dse.py --reuse-trace
```

自定义范围或输入 trace：

```sh
python3 npc/cachesim/dse.py \
  --cache-lines 16,32,64,128 \
  --cache-sizes 4,8,16,32 \
  --ways 1,2,4,8,16

python3 npc/cachesim/dse.py --trace path/to/program.pc --output-dir path/to/result
```

脚本自动跳过 `ways > cache_lines`、不能整除或组数不是 2 的幂的组合。默认替换策略为与 RTL 一致的 RR，可缓存范围与 `Icache.sv` 一致。

TMT 需要按块大小标定。可以传入多个实测代价，或从当前 4 字节 RTL 性能报告读取：

```sh
python3 npc/cachesim/dse.py --reuse-trace \
  --perf-json npc/cachesim/build/microbench-test/baseline.perf.json \
  --penalty 8:40.0 --penalty 16:55.0 --penalty 32:80.0
```

当前 RTL 只正确支持 `SIZE=4` 的单拍回填。因此 8/16/32 字节行的命中和缺失是 cachesim 的功能模型预测；在 RTL 实现整块回填并分别测得缺失代价之前，表中对应 TMT 保持 `—`。不要把 4 字节的平均代价套到其他块大小。

2026-11-16 的默认 `microbench test` trace 共 604,163 次取指。完整 64 组合结果见生成的 `dse.md`。4 字节块的摘要如下，TMT 使用当前 RTL microbench 基线测得的 `4,693,952 / 147,531 = 31.8167` 周期：

| cache_lines | cache_size (B) | best ways | 命中 | 缺失 | 缺失率 | 估计 TMT |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 4 | 1 | 210041 | 317706 | 60.200% | 10108362 |
| 16 | 4 | 1 | 284643 | 243104 | 46.064% | 7734771 |
| 32 | 4 | 2 | 389903 | 137844 | 26.119% | 4385743 |
| 64 | 4 | 8 | 477584 | 50163 | 9.505% | 1596022 |

NEMU 和 RTL 的 microbench PC 流在基准主体结束后、输出阶段首次分叉，最终访问数分别为 604,163 和 605,555；这是设备时序不同造成的正常差异。扫描使用 NEMU trace，RTL 报告只提供平均缺失代价，所以 TMT 是趋势估计，候选参数仍需落实到 RTL 后验证。

## 用 NEMU 导出 SoC 程序的完整 PC 流

项目将讲义中的 `riscv32e-ysyxsoc` 称为 `riscv32e-SoC`。使用同一份 Flash `.bin`，保留启动搬运程序，不要换成 NEMU 架构重编译后的镜像：

```sh
export NEMU_HOME="$PWD/nemu"
export AM_HOME="$PWD/abstract-machine"
make -C nemu -j4
make -C am-kernels/kernels/hello ARCH=riscv32e-SoC image
nemu/build/riscv32-nemu-interpreter --soc --batch \
  --pc-trace=npc/cachesim/build/hello.pc \
  am-kernels/kernels/hello/build/hello-riscv32e-SoC.bin
npc/cachesim/build/cachesim npc/cachesim/build/hello.pc
```

NEMU 应配置为 RV32，运行 RV32E 程序时建议开启 `CONFIG_RVE`。`--pc-trace` 独立于 `CONFIG_TRACE/ITRACE`，不受 itrace 条数窗口限制，包含最后的 `ebreak`。为提高生成速度，可在 `menuconfig` 中关闭常规 trace、DiffTest、watchpoint；无须为 PC trace 开启反汇编。

`--soc` 是显式启用的功能模式：Flash 从 `0x30000000` 启动，支持 SRAM、MROM、Flash、PSRAM、SDRAM、UART、GPIO 和项目使用的 CLINT 计时器地址。补齐了启动代码读取的 `mvendorid/marchid`，并修正 CSR 地址被 I 型立即数符号扩展的问题。不加 `--soc` 保持原 NEMU 地址空间和设备行为。此模式不用于作为 NPC 功能 DiffTest 的共享库 REF。

这是功能模型：UART 始终可发送，CLINT 以指令数推进，不模拟外设等待、异步输入或中断；未实现的外设访问会报错。按时间退出的 benchmark、UART 轮询或交互程序可能与 RTL 走出不同的 PC 流，应使用固定工作量，或使用下面的 RTL 请求 trace。只对运行到 GOOD TRAP 的完整程序结果做整程对比。

## 性能 DiffTest

RTL `Icache` 在请求握手处支持 `+icache_trace=FILE`，独立于 `PERF` 和 `ITRACE`。它记录真实取指请求，包括尚未退休的 `ebreak`，避免将提交计数误当成访问计数。路径所在目录必须存在。

在原有 simenv 环境变量已配置的情况下运行：

```sh
make -C simenv ARCH=riscv32e-SoC PERF=1 \
  IMAGE="$PWD/am-kernels/kernels/hello/build/hello-riscv32e-SoC.bin" \
  ICACHE_TRACE="$PWD/npc/cachesim/build/hello.rtl.pc" \
  PERF_FILE="$PWD/npc/cachesim/build/hello.perf" PERF_JSON=1 sim
npc/cachesim/build/cachesim --json npc/cachesim/build/hello.rtl.pc \
  > npc/cachesim/build/hello.ref.json
python3 npc/cachesim/compare.py \
  npc/cachesim/build/hello.ref.json npc/cachesim/build/hello.perf.json
```

也可直接运行已编译的模拟器：

```sh
PERF_FILE="$PWD/npc/cachesim/build/hello.perf" \
simenv/build/SoC/sim_ysyxSoCFull --batch \
  am-kernels/kernels/hello/build/hello-riscv32e-SoC.bin PERF_JSON=1 \
  +icache_trace="$PWD/npc/cachesim/build/hello.rtl.pc"
```

比较脚本逐项检查访问、命中、缺失、旁路计数；不一致返回 1，输入错误返回 2。确认 PC 流一致后，可以将上述 trace 换成 NEMU 导出的文件作为独立 REF。

每次运行使用一次初始复位、从冷 Cache 开始，并正常结束；中途截断可能留下已接收但尚未计入 LOOKUP 的请求，不能要求计数相等。trace 首行注释记录 RTL 参数；修改 RTL 参数后必须传相同的 cachesim 参数。LRU 和 `--cacheable all` 是探索选项，当前 RTL 的匹配配置是 RR / soc。

## TMT 和参数扫描

性能报告已有 `IC.tmt_cyc`，其口径是可缓存缺失访问在 `AXI_REQ`、`AXI_RESP` 中累计的周期，排除旁路及命中固定开销。

```text
平均缺失代价 = RTL IC.tmt_cyc / RTL IC.miss_cnt
估计 TMT = cachesim miss_cnt × 平均缺失代价
```

`compare.py` 在计数全部通过后输出标定值。没有缺失时无法标定；没有传入 `--miss-penalty` 时，JSON 的代价和估计 TMT 为 `null`，不会虚构默认延迟。

Flash 和 SDRAM 的缺失延迟不同。加入 SDRAM 缓存后，不能继续使用此前仅 Flash 缺失时的 1136 周期。下面从本次完整 RTL 报告取出未舍入的平均值，再在 128 字节容量预算下扫描相联度：

```sh
penalty=$(python3 -c 'import json; c=json.load(open("npc/cachesim/build/hello.perf.json"))["counters"]["IC"]; print(c["tmt_cyc"]/c["miss_cnt"])')
for ways in 1 2 4 8 16 32; do
  npc/cachesim/build/cachesim --block-size 4 --lines 32 --ways "$ways" \
    --miss-penalty "$penalty" --json npc/cachesim/build/hello.pc
done
```

该命令要求报告中有缺失。统一平均代价是粗略模型：即使块大小相同，改变参数也可能改变 Flash/SDRAM 缺失比例，因此候选方案仍需在 RTL 上验证；不同区域分别标定才能进一步提高估计精度。

也可探索 `--block-size 16 --lines 8 --ways 2` 等相同容量配置，但**当前 RTL 仅支持 4 字节单拍回填**，更大块的结果只是功能模型预测，不能直接对照现有 RTL。改变块大小后，应在支持相应整块回填的 RTL 上重新标定缺失代价。相同块大小也需要保持 SoC 延迟配置一致。

当前链接脚本把主程序搬到 SDRAM，RTL 和 `--cacheable soc` 均已允许其取指进入 Cache。SRAM loader、PSRAM 仍走旁路；`--cacheable all` 会额外缓存这些区域，不能用作当前 RTL 的匹配配置。TMT 只用于相同工作负载、缓存属性相同且其他开销近似不变时判断 IPC 趋势；它不直接给出 IPC、频率或面积。改变 cacheable 范围时，原先旁路的等待可能转入 TMT，不能只比较修改前后的原始 TMT 判断快慢。

## 验证

`make -C npc/cachesim test` 包含 11 组测试：手算的冲突、RR/LRU 差异、独立组指针、非 2 的幂路数、块内局部性、旁路边界、SDRAM 上下边界及其与 Flash 的冲突、TMT、输入错误和对比失败检测。

NEMU 与 `PERF=1` SoC 模拟器已构建时：

```sh
make -C npc/cachesim integration
python3 npc/cachesim/tests_soc.py \
  --image am-kernels/kernels/hello/build/hello-riscv32e-SoC.bin
```

脚本逐条核对 NEMU/RTL 的 PC，并核对 cachesim/RTL 的四项计数，日志在 `build/integration/`。当前环境验证结果：

| 程序 | 访问 | 命中 | 缺失 | 旁路 | RTL TMT |
| --- | ---: | ---: | ---: | ---: | ---: |
| 内置循环测试 | 13 | 8 | 5 | 0 | 5680 |
| hello（未替换 mainargs 占位符的 image，SDRAM 可缓存） | 24150 | 6407 | 664 | 17079 | 49492 |

两例的 NEMU 与 RTL PC 流均逐条一致。`hello` 参数、编译结果或 RTL 改动后数值可变化；测试以当次运行对比为准。项目的性能接口需要支持 `VlUnpacked::size()` 的 Verilator；本机测试使用已有的 `~/Downloads/oss-cad-suite/bin/verilator`（5.045），可通过 make 的 `VERILATOR=...` 指定。

## SDRAM 可缓存后的评估（2026-11-08）

使用同一 hello 镜像、同一 24,150 条 PC 流，固定 `SIZE=4, LINES=32, WAYS=1, RR`。请求分类、回填和性能计数共享 RTL 地址判断；cachesim 使用同一规则。修改前后的完整 SoC 仿真均 GOOD TRAP，四项计数与 cachesim 一致。

| 指标 | 修改前（SDRAM 旁路） | 修改后（SDRAM 可缓存） |
| --- | ---: | ---: |
| 取指请求 | 24,150 | 24,150 |
| 命中 | 1,065 | 6,407 |
| 缺失 | 27 | 664 |
| 旁路 | 23,058 | 17,079 |
| Cache AXI 事务（缺失 + 旁路） | 23,085 | 17,743 |
| RTL 总周期 | 1,328,771 | 1,177,198 |
| IPC（退休数 / 总周期） | 0.018174 | 0.020514 |
| RTL TMT | 30,672 | 49,492 |

总周期下降 **11.41%**，IPC 提高 **12.88%**。周期和退休数取自性能 JSON，末尾 `ebreak` 已取指但未退休，因此退休数为 24,149。TMT 增大源于统计覆盖范围扩大：现在包含 SDRAM 缺失等待，不能据此判断性能退步。新配置实测平均缺失代价为 `49492 / 664 = 74.5361445783` 周期。

固定 128 字节数据容量、RR 策略，cachesim 相联度扫描如下；TMT 统一采用上面的平均代价，只作粗估，只有 1 路方案已在本次 RTL 仿真中验证。

| ways | 命中 | 缺失 | 缺失率 | 估计 TMT（周期） |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 6407 | 664 | 9.390% | 49492 |
| 2 | 6427 | 644 | 9.108% | 48001 |
| 4 | 6339 | 732 | 10.352% | 54560 |
| 8 | 6330 | 741 | 10.479% | 55231 |
| 16 | 6327 | 744 | 10.522% | 55455 |
| 32 | 6327 | 744 | 10.522% | 55455 |

本例 2 路的缺失最少；这只是该程序和该替换策略下的结果，不代表主频、面积或所有程序的最佳配置。固定总行数时增加路数会减少组数，并改变 RR 替换过程，缺失数不保证单调下降。RTL 仍保持 1 路。

本次原始性能报告、请求 trace、扫描 JSON/CSV 位于 `build/sdram-eval/`。形式化模型也加入 SDRAM 地址窗口和命中/缺失覆盖点，修正了过期的实例参数名；30 拍 BMC 与 40 拍 cover 任务通过（有界验证，不是无界证明）。RTL 的 21 项性能恒等式全部通过。
