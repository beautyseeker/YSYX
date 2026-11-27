# NPC 性能记录（精简初版）

```sh
make -C npc perf
```

`make -C npc perf_clean` 清空 `perf_runs/` 中的运行产物（含日志、原始报告和旧构建目录），
保留 `.gitignore` 和 `perf_record.tsv`。清理后，表格中已有的报告目录链接将失效。

入口是 `npc/Makefile`，实现是 `npc/scripts/perf.py`，按顺序执行五步：

1. 设置工作区路径。
2. 构建 `riscv32e-SoC` 的 `microbench test` 和启用 PERF 的仿真器。
3. 仿真，检查程序成功与引擎 / RTL 计数一致。
4. 调用 `yosys-sta`，对当前 CPU 综合并分析时序，读取面积和频率。
5. 从报告取值，追加到 `simenv/perf_record.tsv`。

复用普通构建目录；每次的仿真日志、文本报告、JSON 保存在
`simenv/perf_runs/<时间>/`，综合日志是 `synthesis.log`，综合报告和网表在
该次运行的 `synthesis/ysyx_26020061-500MHz/` 中。仿真或综合失败时不追加成功记录。
初版使用固定参数，不支持额外选项和配置文件。

综合顶层为 `ysyx_26020061`，工艺库为 icsprout55，时钟端口为 `clock`，
策略为 `DELAY 1`，目标频率固定为 500 MHz。面积读取 `synth_stat.txt` 的
`Chip area for module`；频率读取 `ysyx_26020061.rpt` 中 Slack 最差的
`core_clock/max` 路径的 `Freq(MHz)`，不是把目标频率填入表格。
这里记录的是标准单元面积和布局前的寄存器到寄存器 setup 频率估计，不是后端签核结果。
需要 `yosys-sta` 的 iEDA、PDK 和支持 slang 的 Yosys；脚本综合时会将本机的
`~/Downloads/oss-cad-suite/bin` 放到该进程 PATH 前面，其余进程沿用原有 PATH。

TSV 是 Tab 分隔的纯文本，可导入表格。列顺序为：时间、IPC、综合频率、
面积、周期数、ICache 命中率 / AMAT / TMT / bypass、退休指令数、程序名、配置名、dirty、commit、报告目录、说明。
`ic_hit_rate_pct` 为可缓存访问的命中率（%，分母为 hit + miss）；
`ic_amat_cycles` 为平均访存时间（周期/次，沿用报告中的 AMAT）；
`ic_tmt_cycles` 为缺失等待总周期；`ic_bypass` 为旁路访问次数。
`artifacts` 是相对于 `simenv/` 的报告目录，最后的 `notes` 留空供手写分析。
列名和取值集中在脚本的 `row` 字典；增删列时同步调整已有表格，脚本不会覆盖旧行。
为兼容已有记录，保留 `config` 列，初版固定为 `soc-microbench-test-v1`。

周期从 CPU 实际复位释放开始，包含启动和最后的结束检测周期；指令数是同一窗口内
的提交次数。EBREAK 在译码阶段触发结束，未到提交沿时不计作退休指令。
此前修正的复位与退出采样时机继续沿用，避免混合不同统计窗口。

正式记录应先提交源码，再评估，最后用后续提交保存表格和报告。`dirty=1` 表示
工作区存在未提交改动，仅 checkout 所列 commit 无法保证复现。已提交版本可用：

```sh
git checkout <commit>
make -C npc perf
```

精简前的记录和原始数据保留；旧记录中的综合结果由当时的综合流程生成。
