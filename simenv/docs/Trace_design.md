# Trace 设计（指针页）

> **状态**：2026-10-16 起本页只做**指针**。正文（记录格式、环文件布局、开关与参数、设备表、波形、边界与坑）
> 已合并进 **[Trace_guide.md](Trace_guide.md)**，它现在是 trace 的唯一权威。
>
> 为什么缩：原 821 行里约 180 行是"今天照着做"需要的内容，其余是逐阶段的"T2/T3/T4 订正"修订流水、
> 交付证据与重复的白话解释（章节号甚至从 §11 跳到 §13）。修订流水与验收证据本来就在
> [refactor-history.md](refactor-history.md) §9–§13，重复一份只会两处走样。
>
> 新引用请写 `见 docs/Trace_guide.md §N`；历史上的引用仍可用下表定位。

## 旧 § → 现在在哪

| 旧章节 | 内容 | 现在的位置 |
|---|---|---|
| §0 | 现状速览（**T1 前**快照，已过时） | 删；当时的读码/实测见 [refactor-history.md](refactor-history.md) §9 |
| §1 / §2 | 结论速览、两层结构、数据流（谁在什么时刻写记录） | [Trace_guide.md](Trace_guide.md) §7 末段（扩展新 kind 的纪律）；装配与分层见 [DESIGN.md](DESIGN.md) §3/§4 |
| §3.1 | 公共骨架（列起点、定长约束） | [Trace_guide.md](Trace_guide.md) §2.1 |
| §3.2 | 各 kind 的记录行（I/M/D/E/F） | [Trace_guide.md](Trace_guide.md) §2.2 |
| §3.3 + §3.3.1 | M/D 行归属指令的 T0 实验与结论 | [refactor-history.md](refactor-history.md) §10.1（结论已写进 [Trace_guide.md](Trace_guide.md) §2.3） |
| §3.4 | 过滤与门控 | [Trace_guide.md](Trace_guide.md) §4 |
| §3.5 | 与 stdout 行为的关系（对拍红线） | [Trace_guide.md](Trace_guide.md) §7 |
| §4（4.1–4.4） | 环文件布局、为什么 mmap、命名与路径、dump | [Trace_guide.md](Trace_guide.md) §3 |
| §5 | WaveTrace：崩溃前一段波形 | [Trace_guide.md](Trace_guide.md) §6 |
| §6 | 设备表（DeviceMap） | [Trace_guide.md](Trace_guide.md) §5（**以 `src/device/devicemap.cpp` 为准**） |
| §7 | 开关与参数总表 | [Trace_guide.md](Trace_guide.md) §4 |
| §8 | 代码改动清单（文件级） | 删；实现就在 `src/core/trace.cpp` / `src/monitor/{itrace,mtrace,dtrace}.cpp` / `src/device/devicemap.cpp` |
| §9 | 不做的事（反模式清单） | [Trace_guide.md](Trace_guide.md) §7 |
| §10、§10.1 | 决策表（12 条）与 #11 的落地口径 | [refactor-history.md](refactor-history.md) §9–§12 |
| §11 | 实施顺序与验收判据（T0–T5） | [refactor-history.md](refactor-history.md) §9–§13（交付证据与逐字节对拍） |
| §13 | 附：调研证据 | 删（结论已进 Trace_guide.md，过程见 refactor-history.md） |
| §14 | 附：白话解释（对应 §10 里 4 条困惑） | 删（不再需要，正文已按"怎么做"组织） |
