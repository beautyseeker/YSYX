# Perf 设计（simenv）

> **2026-11-20 更新**：P2.4 统计口径归一已实现。释放复位后不再隐式执行 15 拍，
> 引擎采 CPU 实际复位状态，EBREAK 在完整步进结束后报告；JSON 新增 `measurement`。
> `make -C npc perf` 的记录与新基线见 [Perf_record.md](Perf_record.md)。
> 下文关于 15 拍 / 若干条偏移与旧基线的内容保留为历史设计记录，不再描述当前行为。

> **状态**：v0.2（2026-10-05）**P0 / P1 / P2（P2.1+P2.2）已落地**，验收证据见 §11 三节"完成记录"。
> P2.3（绘图脚本）、P2.4（引擎/RTL 口径归一）**未做**，理由记在 §11 P2 记录里。
> 本文只定义**接口与数据结构**；落地过程中的订正/偏差都标了「**P0/P1/P2 订正**」，逐条可查。
> 相关文档：[DESIGN.md](DESIGN.md)（分层与红线）、[Trace_guide.md](Trace_guide.md)（`Tracer` 范式，本设计照搬）、
> [refactor-history.md](refactor-history.md) §8（对拍纪律与归一化规则）、[DIFFTEST.md](DIFFTEST.md)。

性能统计的目标不是"指标越多越好"，而是**能回答"这段程序慢在哪、下一步该改哪"**：

1. 指标要能**归因到模块**（IFU / LSU / 仲裁 / 提交），而不是一坨总数；
2. **可扩展**：RTL 模块改名/拆分/新增指标时，Perf 侧改动最小、且靠编译期/启动期断言**早失败**，
   而不是"记得同步"；
3. **机器可读**：文本给人看，JSON/CSV 给脚本与绘图层看；
4. **一次运行内可校验**：恒等式（如"六类之和 == 总周期"）当场判 PASS/FAIL，FAIL 要以非 0 退出码暴露。

- 产物：文本报告（stdout + 可选 `PERF_FILE`）、P1 起可选 JSON。
- 覆盖：IFU 取指六态 / 取指延迟 / 访存区域；LSU 读写延迟 / 访存区域；顶层提交 mix / 分支 / 仲裁等待。
- 采集点：RTL（PMU 定位）；建模·派生·报告·校验：C++（工具定位）。

---

## 0. 现状速览（2026-10-05 读码/实测）

| 环节 | 现状 | 证据 |
|---|---|---|
| 顶层计数器 + 报告 | 全在 `ysyx_26020061.sv` 的一个 `` `ifdef PERF`` 段里：`always_ff` 计数 + `final` 块 `$display` 出报告 + `perf_check` 打印校验行 | `npc/vsrc/core/ysyx_26020061.sv:245-444` |
| 子模块计数器 | IFU 6 态 + 2 组区域数组；LSU 8 标量 + 4 组区域数组；**只声明，不呈现** | `IFU.sv:83-129`、`LSU.sv:182-249` |
| 跨模块取数 | 报告的每一行都在读**别人模块内的信号**：`ifu.ifu_ar_stall_cnt`、`lsu.lsu_load_cycle_cnt`、`ifu_valid`、`ifu_bus.Rready` … | `ysyx_26020061.sv:339-441` |
| 区域分类函数 | 在**公共包** `defs_pkg.sv` 里（`PERF_NR_REGION` / `perf_region_e` / `perf_region()`，按 `PERF_SOC` 二分支） | `simenv/include/defs_pkg.sv:109-145` |
| 编译开关 | `PERF`（Makefile `PERF=1` → `+define+PERF`）+ 冗余的 `` `ifdef VERILATOR`` 双层嵌套；C++ 侧 `SIM_PERF` | `simenv/Makefile:161,170`；`IFU.sv:83-84` |
| 落地路径 | `final` 由 `Simlator::perf_report()` 触发；有 `PERF_FILE` 时用 `dup2` 把 **fd 1** 指向文件、跑完再回显 stdout | `simenv/src/Simulator.cpp`（`perf_report`） |
| 触发点 | `print_trap_state()`（GOOD/BAD trap）、`print_watchdog_state()`、`execute()` 被信号打断时、`atexit`；靠 `finalized` 幂等 | `simenv/src/monitor/monitor.cpp:45,66`；`src/Simulator.cpp` |
| 报告体量（npc/dummy 实测） | **48 行 / 2579 B**，首字节是 `\n`，末字节是 `\n`；仓库里已有黄金样本 `am-kernels/tests/cpu-tests/build/dummy-riscv32e-npc.perf` | `wc -lc` + `od -c` 实测 |
| **口径差异（实测）** | 同一次运行：RTL 报告说 `cycles 2501 insts 558`，引擎说 `[555] inst / [2485] cycles` → **+16 拍 / +3 条** | 见 §3.4 |
| 冒烟是否比 perf 文本 | **不比**：`run_smoke.sh` 只看 `HIT A GOOD/BAD TRAP!` | `simenv/tests/run_smoke.sh:159-171` |
| 真正的 perf 验收 | 阶段对拍：12 例 stdout **归一化后逐字节 diff**，归一化只允许去掉"本来就该变"的部分，**perf 内容必须逐字节一致** | `refactor-history.md:254` |

结论：**采集已经就位且分布在正确的模块里，缺的是"分层 + 扁平接口 + C++ 接管派生/呈现/校验"**；
不需要推翻重写，需要一次**结构收敛**。

---

## 1. 结论速览（本设计的三个判断）

1. **不是二选一，是按角色切分**：
   - **采集留在 RTL**（PMU 定位）：只有硬件知道"AR 没被仲裁到""HOLD 等后端"这些瞬态；
   - **数据模型 / 派生 / 报告 / JSON / 校验抽成 C++ 成员类**（工具定位），照搬 `Tracer` 的
     "引擎值成员 + 唯一装配点"范式。
2. **边界是"扁平数值 ABI"，不是层次化引用**：RTL 只保证**索引顺序**，把 N 个 64 bit 字
   （含 2 字自描述头）拼成 `perf_flat[]`；C++ 侧用**描述符表**给它名字/单位/公式。
   **名字与单位的唯一真相源是 C++ 描述符表**，RTL 里不再出现任何格式化字符串。
3. **旧实现整体删除，不留双轨**：`final` 块、块内 `$display`、`perf_check`、`ifu.*`/`lsu.*`
   跨模块引用、`dup2` 重定向**全部删掉**（决策 #1、#2）。

---

## 2. 现状为什么不可扩展（8 条）

| # | 问题 | 后果 |
|---|---|---|
| 1 | **采集与呈现混在一个 `final` 块** | 想加一列格式就得动 RTL；RTL 改动风险溢出到报告 |
| 2 | **跨模块层次引用** `ifu.xxx` / `lsu.xxx`（共 20+ 处） | 模块改名/拆分 = 编译直接挂；且违反"模块边界"直觉 |
| 3 | **硬编码 `$display` 格式**（`%10s %7.2f%%`…） | 列宽/百分比/除零策略散在 RTL，改一处要重编译整个仿真器 |
| 4 | **无机器可读输出** | 画图只能正则抠文本；无法进 CI 做阈值判定 |
| 5 | **编译期强绑定** | `perf_region()` 混进公共 `defs_pkg.sv`；`PERF`×`VERILATOR` 双层嵌套 |
| 6 | **校验不返回失败** | `perf_check` 只打印 `[FAIL]`，进程照样 0 退出 → 一致性回归无人守 |
| 7 | **只在 run 末单点采样** | 无法回答"第 3 个 ROI 窗口里 IFU 在等什么" |
| 8 | **口径不自洽**（§3.4） | 同一份运行里两个 `cycles`/`insts` 数不一致，读者无法判断信谁 |

---

## 3. 总体设计

### 3.1 分层

```
┌─ RTL（采集，PMU 定位）────────────────────────────────────────────┐
│ 各模块内：perf_ctr 实例（只有"计数"语义，无格式化）                │
│   IFU: 6 态 + 区域数组   LSU: 8 标量 + 4 区域数组                  │
│ 顶层：commit mix / gap / 仲裁等待 / 2 个"末拍活信号"               │
│        └── 拼成 logic [63:0] perf_flat [PERF_NR_CNT]               │
│             （verilator public_flat_rd；[0]=ABI, [1]=长度）        │
└───────────────────────────┬───────────────────────────────────────┘
                            │ IDut::read_perf(uint64_t*)   ← 唯一通道
┌─ C++（建模/派生/呈现，工具定位）───────────────────────────────────┐
│ Perf（引擎值成员，同 Tracer）                                      │
│   ├─ 描述符表 kPerfDescs[]（名字/单位/所属模块/索引）              │
│   ├─ capture()  → raw_ 快照 + ABI/长度断言                         │
│   ├─ report(fp) / dump_json(fp)  → 纯呈现（循环 + 描述符驱动）      │
│   └─ check()    → 恒等式列表，FAIL 累计 → 非 0 退出                │
│ PerfObserver（CommitObserver）：补"提交级"派生（P1）               │
└───────────────────────────────────────────────────────────────────┘
```

### 3.2 数据流（谁在什么时刻写 / 读）

| 时刻 | 动作 | 归属 |
|---|---|---|
| 每拍（RTL 上升沿） | 各 `perf_ctr` 按自己的 `inc` 累加 | RTL 模块内 |
| 每拍（引擎） | `statistic.cycle_nr++`；退休拍 `inst_nr++`，通知 `on_commit` | `Simlator::step()` |
| 退休拍 | `PerfObserver::on_commit()`（P1 起） | `src/core/observers.cpp` 装配 |
| run 末 / trap / 看门狗 / 信号 | `Simlator::perf_report()`（`finalized` 幂等） | 引擎 |
| 报告时 | `perf.capture()` → `read_perf()` → `report()/dump_json()/check()` | C++ `Perf` |

> **不改触发点**：`perf_report()` 的四处调用点（trap / 看门狗 / 信号 / atexit）保持原样，
> 这样报告在 stdout 里的**位置与顺序**不变（P0 保真的前提之一）。

### 3.3 与 DESIGN.md 红线的对齐

| 红线 | 本设计如何满足 |
|---|---|
| 只有 `src/platform/*` 能碰 Verilator 生成物 | 层次化访问只出现在两个适配器的 `perf_count()/read_perf()` 里；`src/core` 只见 `uint64_t*` |
| 引擎里不写每拍功能代码 | 计数在 RTL；提交级派生放 `PerfObserver`（`src/core/observers.cpp` 唯一装配点） |
| 开关用编译期 + 运行期 | 编译期 `SIM_PERF`/`PERF` 决定"有没有 Perf"；运行期 `PERF_DETAIL/PERF_JSON/PERF_SNAP` 决定"打印多少" |

### 3.4 关键实测：RTL 计数与引擎统计**不同口径**（P0 必须尊重的事实）

同一次 npc/dummy 运行里同时打印了两个"周期数"：

```
RTL 报告      : cycles 2501  insts 558  IPC 0.2231  CPI 4.48      ← perf_cycle_cnt / ifu_fire_cnt
引擎 trap 行  : [555] inst cost [2485] cycles CPI=4.48            ← statistic.inst_nr / cycle_nr
```

差 **+16 拍 / +3 条**。原因（读码确认，非猜测）：

- `IDut.hpp:15` 的 `kResetHoldCycles = 15`；`reset_sequence()` = `tick(15)` 拉高 reset + `tick(15)` 拉低 reset
  （`src/platform/npc.cpp:64-69`）。
- **后半段那 15 拍 rst_n 已释放**：RTL 的 `perf_*` 计数器（`@(posedge clk) ... if (!rst_n) 清零 else 累加`）
  **照常计数**，IFU 也在这 15 拍里跑完了若干次握手 → 多出 16 拍与 3 次 fire。
- 而 `statistic` 在 `reset_sequence()` **之后**才 `reset()`，且只在 `step()` 里自增 → 不含这 15 拍。

**对设计的三个直接后果**（P0 的硬约束）：

1. 报告的 `cycles`（`perf_cycle_cnt`）与 `insts`（`ifu_fire_cnt`）**必须仍从 RTL 读**，
   不能改成 `statistic.cycle_nr/inst_nr`——否则 P0 对拍逐字节必挂。
2. 「派生」能否在 C++ 里算出**同样的数字**，取决于是否存在恒定基准差：经确认差值是**恒定的**
   （两边每拍都 +1，只是起点差 15 拍），所以**两拍之间的增量（`fire-to-fire` 间隔）逐位相等**；
   但**绝对基准不同**，因此 `sum(class cycles) + tail == cycles` 这类恒等式里的 `tail`
   必须用 **RTL 自己的 `perf_gap`**（导出一个字），不能拿引擎拍数硬凑。
3. 这个差异本身是旧实现的**口径瑕疵**（同一份运行里两个 `cycles` 不一致）。修它 = 改基线，
   放到 **P2** 并显式记录（决策 #6）。

---

## 4. RTL 侧接口

### 4.1 `npc/vsrc/core/perf_pkg.sv`（骨架，**唯一**的索引真相源）

放 `npc/vsrc/core/` 会被 `simenv/Makefile` 的 `find $(VSRC_DIR) -name '*.sv'` 扫到，但**必须再改一行 Makefile**：
Verilator 按**命令行顺序**解析文件，`import perf_pkg::*` 出现在 package 声明之前会报
`Reference to 'perf_region_e' before declaration`，而 `find | sort` 恰好把 `perf_pkg.sv` 排在
`IFU.sv`/`LSU.sv` 之后（P0 实测踩到，已推翻了"不用改 Makefile"的原判断）。现在 `simenv/Makefile`
把 `perf_pkg.sv` 与 `defs_pkg.sv` 一起放进 `PKG_SV` 置顶，并从 find 结果里滤掉重复的那一份。

```systemverilog
`ifndef PERF_PKG_SV
`define PERF_PKG_SV
package perf_pkg;

    // ---- 自描述头：C++ 一次读回就校验 ABI 与长度 ----
    localparam int PERF_ABI_VERSION = 3;   // 增删/重排任何计数器必须 +1，C++ 同步（v2=HIST，v3=IFU 语义+IC）
    localparam int PERF_HDR_WORDS   = 2;   // perf_flat[0]=ABI, perf_flat[1]=PERF_NR_CNT

    // ---- 地址区域（从 defs_pkg.sv:109-145 原样迁入；平台差异集中在这一处）----
`ifdef PERF_SOC
    localparam int PERF_NR_REGION = 8;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_SRAM, RG_MROM, RG_FLASH, RG_PSRAM, RG_SDRAM, RG_CLINT, RG_MMIO, RG_OTHER
    } perf_region_e;
    function automatic perf_region_e perf_region(input logic [31:0] addr); /* 原实现原样搬 */ endfunction
`else
    localparam int PERF_NR_REGION = 4;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_PMEM, RG_UART, RG_CLINT, RG_OTHER
    } perf_region_e;
    function automatic perf_region_e perf_region(input logic [31:0] addr); /* 原实现原样搬 */ endfunction
`endif

    // ---- 指令分类（保持 RTL：它是"计数器写入地址"的编码）----
    localparam int PERF_NR_ICLASS = 11;
    typedef enum logic [3:0] {
        IC_ALU_R, IC_ALU_I, IC_UPPER, IC_LOAD, IC_STORE, IC_BRANCH,
        IC_JAL, IC_JALR, IC_CSR, IC_SYSTEM, IC_OTHER
    } inst_class_e;
    function automatic inst_class_e inst_class(input logic [31:0] inst); /* 原实现原样搬 */ endfunction

    // ---- 块内序号 + 块基址（块的顺序就是 perf_flat 的顺序）----
    // HDR
    localparam int HDR_ABI = 0, HDR_NR = 1;

    // IFU：6 个取指状态 + 区域[计数,周期]
    localparam int IFU_BASE = PERF_HDR_WORDS;
    localparam int IFU_REQ_STALL = 0, IFU_REQ_HS = 1, IFU_RESP_STALL = 2,
                   IFU_FETCH = 3, IFU_HOLD_STALL = 4, IFU_FIRE = 5,
                   IFU_RGN_CNT = 6,                  IFU_RGN_CYC = 6 + PERF_NR_REGION,
                   IFU_NR_CNT  = 6 + 2*PERF_NR_REGION;

    // LSU：8 个标量 + 区域[读计数,读周期,写计数,写周期]
    localparam int LSU_BASE = IFU_BASE + IFU_NR_CNT;
    localparam int LSU_LOAD_CNT = 0, LSU_LOAD_CYC = 1, LSU_AR_STALL = 2, LSU_R_STALL = 3,
                   LSU_STORE_CNT = 4, LSU_STORE_CYC = 5, LSU_AW_W_CYC = 6, LSU_B_STALL = 7,
                   LSU_LD_RGN_CNT = 8,                    LSU_LD_RGN_CYC = 8 +   PERF_NR_REGION,
                   LSU_ST_RGN_CNT = 8 + 2*PERF_NR_REGION, LSU_ST_RGN_CYC = 8 + 3*PERF_NR_REGION,
                   LSU_NR_CNT = 8 + 4*PERF_NR_REGION;

    // TOP：提交级累加 + 末拍活信号
    localparam int TOP_BASE = LSU_BASE + LSU_NR_CNT;
    localparam int TOP_CYCLE = 0, TOP_GAP = 1, TOP_EXU_DONE = 2, TOP_BRANCH_TAKEN = 3,
                   TOP_IC_ARB_WAIT = 4, TOP_LSU_RD_ARB_WAIT = 5, TOP_LSU_WR_ARB_WAIT = 6,
                   TOP_CLASS_CNT = 7, TOP_CLASS_CYC = 7 + PERF_NR_ICLASS,
                   TOP_LIVE_IFU_VALID    = 7 + 2*PERF_NR_ICLASS,
                   TOP_LIVE_IFU_INFLIGHT = 8 + 2*PERF_NR_ICLASS,
                   TOP_NR_CNT = 9 + 2*PERF_NR_ICLASS;     // 7 + 22 + 2 = 31

    // HIST（v2）：两段延迟直方图，追加在末尾
    localparam int HIST_BASE = TOP_BASE + TOP_NR_CNT, HIST_NR_BUCKET = 8;
    localparam int HIST_IFU_FETCH = HIST_BASE, HIST_LSU_LOAD = HIST_BASE + HIST_NR_BUCKET,
                   HIST_NR_CNT = 2 * HIST_NR_BUCKET;

    // IC（v3）：命中/缺失/直通 + 五态 + 访问类别拍数 + AXI 事务直方图（桶在主块内，不与 HIST 块混放）
    localparam int IC_BASE = HIST_BASE + HIST_NR_CNT;
    localparam int IC_INST_CNT = 0, IC_HIT_CNT = 1, IC_MISS_CNT = 2, IC_BYPASS_CNT = 3,
                   IC_IDLE_CYC = 4, IC_LOOKUP_CYC = 5, IC_AR_CYC = 6, IC_R_CYC = 7, IC_RESP_CYC = 8,
                   IC_CBL_CYC = 9, IC_HIT_CYC = 10, IC_BYPASS_CYC = 11,          // 拍数按访问类别归属
                   IC_RESP_CBL_CYC = 12, IC_RESP_HIT_CYC = 13,                   // RESP 中纯等消费端
                   IC_HIST_AXI = 14,
                   IC_MISS_STALL_CYC = 14 + HIST_NR_BUCKET,                      // TMT：miss 等后端
                   IC_NR_CNT = 15 + HIST_NR_BUCKET;

    // 以后每加一块：Xxx_BASE = 上一块基址 + 上一块大小
    localparam int PERF_NR_CNT = IC_BASE + IC_NR_CNT;
    // npc: 2 + 14 + 24 + 31 + 16 + 23 = 110    SoC: 2 + 22 + 40 + 31 + 16 + 23 = 134
endpackage
`endif
```

**两条设计要点**

- **不用 packed struct**：packed struct **不能含 unpacked array**（区域是数组），而边界最终要的
  正是一个可整块拷贝的数值数组；`logic [63:0] x [N]`（unpacked）已被现有 `gpr[]` 证明可被
  `public_flat_rd` + `DUT_TOP_SIG(...).size()` 读取。
- **`TOP_LIVE_IFU_VALID` / `TOP_LIVE_IFU_INFLIGHT`**：现有两条校验
  （`IFU fetch == fire + inst in HOLD`、`IFU req hs == fetch + fetch in flight`，见
  `ysyx_26020061.sv`）用的是**报告时刻的活信号** `ifu_valid` / "IFU 是否在等响应"。
  要搬到 C++，就必须把这两个 0/1 也当成一个字导出来。v3 起 `INFLIGHT = !ifu_valid && !icache_resp_ready`
  （三态互斥 ⇒ 等价于 `current == WAIT_RD`），不再借用 `inst_bus.Rready`（那是 Icache 自己的 AXI 口）。

### 4.2 计数原语 `npc/vsrc/core/perf_ctr.sv`

```systemverilog
module perf_ctr #(parameter int W = 64) (
    input  logic         clk, rst_n, inc,
    output logic [W-1:0] val
);
`ifdef PERF
    logic [W-1:0] v;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) v <= '0; else if (inc) v <= v + 1'b1;
    assign val = v;
`else
    assign val = '0;
`endif
endmodule
```

效果：**加一个计数器 = 一行实例化**，"怎么扩展"从"读 200 行 `final`"变成"抄一行"：

```systemverilog
perf_ctr u_req_stall(.clk, .rst_n, .inc(current == IDLE && !icache_req_ready),
                      .val(perf_blk[perf_pkg::IFU_REQ_STALL]));
```

> 备选（若嫌例化噪音）：宏 `PERF_COUNT(idx, inc)` 展开成局部 `logic` + `always_ff`。
> 本设计选**模块**：可综合、可 lint、可被 `bind`/`hier` 检查、调试时能单独拉出来看波形。

### 4.3 模块契约（以 IFU 为例）

```systemverilog
module IFU #(...) (
    ...,
    output logic [63:0] perf_blk [perf_pkg::IFU_NR_CNT]   // 只暴露"自己的块"
);
```

- 模块内**零 `$display`**、**零跨模块引用**（`ifu.*` / `lsu.*` 不再出现在别人文件里）。
- `import perf_pkg::*`、`perf_blk` 端口与模块内的计数器段都在**双锁**内（§4.5）：非 Verilator 或没开
  `PERF` 时，端口**本身不存在**（顶层接线也同锁条件化），不留 undriven/unused 噪声。
- 模块**改名/拆分**只影响顶层接线；C++ 完全无感（它只认描述符表里的 `module` 字符串）。
- 端口优先用 unpacked array；**P0 第一步先做 5 行小样**确认 Verilator 5.045 对
  `output logic [63:0] x [N]` 端口的支持。若不支持，端口退化为
  `output logic [N-1:0][63:0] perf_blk`（packed 2D，端口一定支持），**边界 `perf_flat` 不变**。

### 4.4 顶层聚合与扁平化（`ysyx_26020061.sv`）

```systemverilog
logic [63:0] ifu_perf [perf_pkg::IFU_NR_CNT];
logic [63:0] lsu_perf [perf_pkg::LSU_NR_CNT];
IFU ... (.perf_blk(ifu_perf), ...);
LSU ... (.perf_blk(lsu_perf), ...);

logic [63:0] perf_flat [perf_pkg::PERF_NR_CNT] /* verilator public_flat_rd */;
always_comb begin
    perf_flat[perf_pkg::HDR_ABI] = perf_pkg::PERF_ABI_VERSION;
    perf_flat[perf_pkg::HDR_NR ] = perf_pkg::PERF_NR_CNT;
    for (int i = 0; i < perf_pkg::IFU_NR_CNT; i++) perf_flat[perf_pkg::IFU_BASE + i] = ifu_perf[i];
    for (int i = 0; i < perf_pkg::LSU_NR_CNT; i++) perf_flat[perf_pkg::LSU_BASE + i] = lsu_perf[i];
    // TOP_* 由顶层自己的 perf_ctr 写 top_perf[]，再由这一段聚合回 perf_flat
end
```

- 上面整段（含 `perf_flat`、聚合、`ifu_perf`/`lsu_perf` 与两处 `.perf_blk()` 连接）同样在**双锁**内
  （§4.5）：关锁时顶层没有任何 perf 痕迹。

- 顶层自己的计数器也统一用 `perf_ctr`，但**写进自己的 `top_perf[]`，不直接写 `perf_flat[]`**：
  `perf_flat` 只由上面那一个 `always_comb` 驱动（同一数组被多处驱动时 Verilator 会静默合并、
  读到 0，P0 实测踩到一次）。
- `TOP_GAP` / `TOP_CLASS_CYC[]` 是**累加器**（fire 拍清零、或累加"距上次 fire 的拍数"），
  不是"一拍一加"，仍用一个 `always_ff` 写 `top_perf`。
- **删掉**：`perf_div()`、`perf_check()`、整个 `final` 块；`perf_region()` 从 `defs_pkg.sv` 迁到
  `perf_pkg.sv`（`defs_pkg.sv:109-145` 整段删除）。
- **`inst_class()` / `perf_region()` 留在 RTL 是有意的**：它们是"计数器写入地址"的编码，属于**采集**。
- **留给 C++ 的才是"派生"**：`insts/cycles/no_fire/fetch_cycles/IPC/CPI`、所有比值与均值、
  11 类 mix 的百分比、全部 12 条恒等式。

### 4.5 编译开关（**双锁**）

- `PERF`：`simenv/Makefile` 的 `PERF=1` → `+define+PERF`（RTL）+ `-DSIM_PERF=$(PERF)`（C++）。语义 = **要不要统计**。
- `VERILATOR`：Verilator 自己定义，**综合器永远不会定义它**。语义 = **只准在仿真里存在**。
- **两把锁必须同时开着**（`` `ifdef PERF`` + `` `ifdef VERILATOR`` 嵌套；任一关闭则整段不存在）。
  只留 `PERF` 是危险的：宏名太通用，综合/上板脚本一旦误 `-DPERF`，同一份 RTL 就会真的例化
  ~69 个 64 位计数器 + 71 字聚合总线（能不能被 DCE 掉取决于工具、层次展平与 `keep`/debug 属性，
  赌不起）。`VERILATOR` 是"工具自己定义、综合器永不为真"的锁，不依赖任何人记性。
- **覆盖面（一处不漏）**：`perf_pkg.sv` 包体、`perf_ctr.sv`、`IFU.sv`/`LSU.sv`（`import` + `perf_blk`
  端口 + 计数器段）、顶层（`import` + `ifu_perf`/`lsu_perf` + `perf_blk` 连接 + 聚合 + TOP 段）。
- **关锁时的形态**：什么都看不见 —— 没有 package、没有端口、没有聚合。整关比"留端口给零值"好：
  不引入 undriven/unused 噪声，模块接口在综合侧也是干净的。
- `perf_ctr` 内部另留一层 `else assign val = '0` 兜底（万一被不带锁地例化，也只是常量）。
- 为什么不用 `PERF` + `ifndef SYNTHESIS`：那要靠综合流程"记得"加 `-DSYNTHESIS`，靠人记性。

---

## 5. C++ 侧接口

### 5.1 `IDut` 扩展（`simenv/include/core/IDut.hpp`）

```cpp
class IDut {
    ...
    // ---- 性能计数器（P0 新增；见 docs/Perf_design.md §4.1）----
    // 语义：把 RTL 的 perf_flat[]（含 2 字头）整块快照回宿主；只有平台适配器知道层次路径
    virtual size_t perf_count() const = 0;                  // = perf_flat 元素个数
    virtual void   read_perf(uint64_t *out) const = 0;      // out 至少 perf_count() 个
};
```

两个适配器（`src/platform/{npc,SoC}.cpp`）各自实现，写法与既有 `gpr[]` 完全同构：

```cpp
size_t DutNpc::perf_count() const { return DUT_TOP_SIG(top_->rootp, perf_flat).size(); }
void   DutNpc::read_perf(uint64_t *out) const {
    auto &a = DUT_TOP_SIG(top_->rootp, perf_flat);
    for (size_t i = 0; i < a.size(); ++i) out[i] = static_cast<uint64_t>(a[i]);
}
```

> **接口预算**：`IDut` 现在 8 个方法，加这两个正好 **10**（README §3.2 的上限）。
> P1 若确定 RTL 不再有 `final` 块，`final()` 可以退休 → 回到 9。**这一步不新增第 11 个方法**，
> 也就是说：以后再加 perf 相关的读取能力，只能扩 `perf_flat` 的**字**，不能扩方法（这是刻意的约束）。

### 5.2 `simenv/include/core/Perf.hpp`（骨架）

```cpp
#pragma once
// =============================================================================
// Perf.hpp —— 性能数据的"模型 + 派生 + 呈现 + 校验"（见 docs/Perf_design.md）
// -----------------------------------------------------------------------------
// 定位：引擎值成员（同 Tracer）。采集在 RTL，本类只吃 perf_flat[] 这份扁平快照。
// =============================================================================
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

class IDut;

namespace perfx {   // ← 与 npc/vsrc/core/perf_pkg.sv 一一对应（见 §5.4）
struct Desc {
    const char *module;   // "IFU" / "LSU" / "TOP"
    const char *name;     // "ar_stall"
    const char *unit;     // "cycles" / "count"
    int         idx;      // perf_flat 下标
};
extern const Desc   kDescs[];
extern const size_t kNrDescs;
extern const char  *const kInstClassNames[];   // 11 项，顺序必须等于 inst_class_e
extern const char  *const kRegionNames[];      // PERF_NR_REGION 项，顺序 = perf_region_e
extern const uint32_t kAbiVersion;
extern const size_t   kExpectedCount;
}  // namespace perfx

class Perf {
public:
    void bind(IDut &dut);          // 记下 perf_count()（0 表示该构建没编 perf）
    void reset();                  // sim.reset() 时调用（P1 的 ROI 快照用）
    void capture();                // read_perf(raw_) + 校验 ABI/长度（不匹配 → Assert 早失败）
    void report(FILE *fp) const;   // 人类可读文本
    void dump_json(FILE *fp) const;// 机器可读（P1）
    bool check() const;            // 恒等式校验；返回 false → 引擎以非 0 退出（P1）

    // 提交级派生（P1 起由 PerfObserver 喂；P0 不启用）
    void on_commit(uint64_t cycle_nr, uint32_t inst, uint32_t pc, uint32_t pc_next);

private:
    // 命名的取值器（唯一允许碰 raw_ 的地方；让 check() 读起来像 RTL 的表达式）
    uint64_t at(int idx) const { return raw_[idx]; }
    uint64_t ifu(int k) const { return raw_[perfx::IFU_BASE + k]; }
    uint64_t lsu(int k) const { return raw_[perfx::LSU_BASE + k]; }
    uint64_t top(int k) const { return raw_[perfx::TOP_BASE + k]; }
    uint64_t sum_ifu_region_cycles() const;
    uint64_t sum_class_cycles() const;
    uint64_t sum_class_counts() const;

    std::vector<uint64_t> raw_;
    IDut   *dut_ = nullptr;
    // P1：提交级累加器（iclass_cnt[]/iclass_cycle[]/last_commit_cycle/...）
};
```

**为什么是"引擎值成员"**（照抄 `Tracer` 的判断）：报告要挂在引擎既有钩点上（run 末 / trap /
看门狗 / 信号 / atexit），且"采一次 → 多处打印（stdout + JSON + 校验）"必须共享**同一份快照**，
不能各观察者各采一次。

**为什么 `capture()` 与 `report()` 分开**：`capture()` 在 `perf_report()` 里只调一次，
但 `report()` 之后可能要再 `dump_json()` / `check()`；三次调用读的是同一份 `raw_`。

### 5.3 描述符表（加指标 = 加一行）

```cpp
namespace perfx {
const Desc kDescs[] = {
  // module  name              unit      idx
  {"IFU", "req_stall",         "cycles", IFU_BASE + IFU_REQ_STALL},
  {"IFU", "req_hs",            "cycles", IFU_BASE + IFU_REQ_HS},
  {"IFU", "resp_stall",        "cycles", IFU_BASE + IFU_RESP_STALL},
  {"IFU", "fetch",             "cycles", IFU_BASE + IFU_FETCH},
  {"IFU", "hold_stall",        "cycles", IFU_BASE + IFU_HOLD_STALL},
  {"IFU", "fire",              "count",  IFU_BASE + IFU_FIRE},
  {"LSU", "load_cnt",          "count",  LSU_BASE + LSU_LOAD_CNT},
  {"LSU", "load_cycle",        "cycles", LSU_BASE + LSU_LOAD_CYC},
  {"LSU", "ar_stall",          "cycles", LSU_BASE + LSU_AR_STALL},
  {"LSU", "r_stall",           "cycles", LSU_BASE + LSU_R_STALL},
  {"LSU", "store_cnt",         "count",  LSU_BASE + LSU_STORE_CNT},
  {"LSU", "store_cycle",       "cycles", LSU_BASE + LSU_STORE_CYC},
  {"LSU", "aw_w_cycle",        "cycles", LSU_BASE + LSU_AW_W_CYC},
  {"LSU", "b_stall",           "cycles", LSU_BASE + LSU_B_STALL},
  {"IC",  "inst_cnt",          "count",  IC_BASE + IC_INST_CNT},   // 其余 IC 行同理
  {"TOP", "cycle",             "cycles", TOP_BASE + TOP_CYCLE},
  {"TOP", "gap",               "cycles", TOP_BASE + TOP_GAP},
  {"TOP", "exu_done",          "count",  TOP_BASE + TOP_EXU_DONE},
  {"TOP", "branch_taken",      "count",  TOP_BASE + TOP_BRANCH_TAKEN},
  {"TOP", "ic_arb_wait",       "cycles", TOP_BASE + TOP_IC_ARB_WAIT},
  {"TOP", "lsu_rd_arb_wait",   "cycles", TOP_BASE + TOP_LSU_RD_ARB_WAIT},
  {"TOP", "lsu_wr_arb_wait",   "cycles", TOP_BASE + TOP_LSU_WR_ARB_WAIT},
};
const size_t kNrDescs = sizeof(kDescs) / sizeof(kDescs[0]);
}  // namespace perfx
```

- **块内数组**（区域 / 指令类）不逐个进 `kDescs`：它们由 `module+前缀+名字表` 生成：
  `IFU_RGN_CNT + i` ↔ `"IFU"` + `kRegionNames[i]` + `"_fetch_cnt"`。
  这样平台换 `PERF_NR_REGION`（4 ↔ 8）时，**描述符表不用重写**。
- 报告与 JSON 都**只**遍历这张表 → 加指标时渲染代码零改动。
- 单位 `"cycles"`（越小越好，用于"占比/直方图"语义）与 `"count"`（越大越多）区分开，
  P1 的占比行（`% of no_fire`）只对 `cycles` 类的 IFU 行生效。

### 5.4 索引镜像与"早失败"（本设计**唯一**需要人工同步的地方）

C++ 侧把 `perf_pkg.sv` 的常量**镜像**成一组 `constexpr`，并对平台差异做 `#if` 分支：

```cpp
namespace perfx {
#if defined(PLATFORM_SOC)
constexpr int kRegion = 8;
#else
constexpr int kRegion = 4;
#endif
constexpr int kInstClass = 11;
constexpr int kHdr       = 2;
constexpr int IFU_BASE = kHdr;
constexpr int IFU_REQ_STALL = 0, /* ... 与 perf_pkg.sv 逐字对应 ... */
constexpr int IFU_NR_CNT = 6 + 2*kRegion;
constexpr int LSU_BASE = IFU_BASE + IFU_NR_CNT;
constexpr int LSU_NR_CNT = 8 + 4*kRegion;
constexpr int TOP_BASE = LSU_BASE + LSU_NR_CNT;
constexpr int TOP_NR_CNT = 9 + 2*kInstClass;
constexpr uint32_t kAbiVersion  = 1;                          // == PERF_ABI_VERSION
constexpr size_t   kExpectedCount = TOP_BASE + TOP_NR_CNT;    // == PERF_NR_CNT
}  // namespace perfx
```

三道防线（**不匹配就当场死**，而不是印出莫名其妙的数）：

| 防线 | 检查 | 失败表现 |
|---|---|---|
| 编译期（同平台内） | `static_assert(perfx::kHdr == 2)`、`kExpectedCount` 的算术自洽 | 编译失败 |
| 启动期 | `bind()`：`dut.perf_count() == 0` → `Log("perf 未编进 RTL")` 后**直接跳过**整块 perf | 不报错，安静降级 |
| 报告期 | `capture()`：`raw_[HDR_ABI] == kAbiVersion` 且 `raw_[HDR_NR] == kExpectedCount` | `Assert` 失败（带两个值） |

> **P1 可选增强**：`simenv/tests/` 里加一条脚本，从 `perf_pkg.sv` 里抽出 `localparam` 与
> `enum` 名，生成 `perf_descs.inc`。本设计的立场是**先不上生成器**（多一套工具 = 多一处会坏的东西），
> 靠上面三道防线兜住即可；若将来指标增删频繁到"每次都忘改 C++"，再启用（决策 #4）。

### 5.5 引擎接线（`simenv/src/Simulator.cpp`）

```cpp
void Simlator::perf_report() {
    if (finalized) return;
    finalized = true;
#if SIM_PERF
    perf.capture();                     // 读 perf_flat（含 ABI/长度断言）
    const char *path = std::getenv("PERF_FILE");
    FILE *fp = (path && path[0]) ? fopen(path, "w") : nullptr;
    perf.report(fp ? fp : stdout);      // ← 直接写文件/终端，不再 dup2 重定向 fd 1
    if (fp) { fclose(fp); }
    if (config.perf().json) { /* 另开 <PERF_FILE>.json 或 stdout */ perf.dump_json(jf); }
    if (!perf.check()) {                // P1：校验失败 → 记录，由调用方决定退出码
        Log("perf consistency check FAILED");
    }
#endif
    report_trace_at_exit();
}
```

- **删掉 `dup2`/`dup`/`rewind` 那一套**（`$display` 才需要重定向 stdout；`fprintf(fp)` 不需要）。
- **P0 的 stdout 保真**：旧实现把报告写进文件后还会**回抄到 stdout**（`fread` + `fwrite`），
  所以给 `PERF_FILE` 时现在是 `report(fp)` + `report(stdout)` 双写后再打
  `perf report saved to <path>`（保真清单 10 要求 stdout 逐字节不变；P1 再决定是否只写文件）。
- **保留** `printf("perf report saved to %s\n", path)` 这一行到 stdout（P0 的 stdout 保真项之一）。
- `dut->final()`：P0 先**保留调用**（RTL 里已没有 `final` 块，调用它等于空转），
  P1 决定是否让它退休（决策 #3）。
- `Simlator.hpp` 加成员 `Perf perf;`（`Tracer tracer;` 旁边）；`Simlator::init()` 里
  `perf.bind(*dut)`；`Simlator::reset()` 里 `perf.reset()`。

### 5.6 运行期参数（`simenv/include/core/Config.hpp` 加 `PerfConfig`）

| 参数 | 默认 | 作用 | 阶段 |
|---|---|---|---|
| `PERF_JSON=1` | 0 | 额外落盘 JSON（给绘图/CI） | P1 |
| `PERF_DETAIL=0/1/2` | 1 | 0=只打总览；1=分模块；2=逐计数器 | P1 |
| `PERF_SNAP=<cycles>` | 0 | ROI 快照间隔（0=只在结束时采一次） | P2 |
| `PERF_CHECK_EXIT=1` | 0 | 校验失败时以非 0 退出（默认只告警，免得打断交互式调试） | P1 |

沿用既有 `Config::parse` 的 `KEY=value` 约定（`include/core/Config.hpp`），
**不**新增环境变量以外的解析路径。

---

## 6. 报告与序列化

### 6.1 P0 的**保真清单**（逐字节对齐的合同）

黄金样本：`am-kernels/tests/cpu-tests/build/dummy-riscv32e-npc.perf`
（48 行 / 2579 B，首字符 `\n`，末字符 `\n`）。P0 完成时，**同一镜像**必须产出**逐字节相同**的文件。

> **P1 订正（2026-10-05）**：下面 10 条保真清单是 **P0 的合同**；P1 起文本已按 §6.2 改成描述符驱动，
> 同一个样本文件被**一次性显式重基线**为 **73 行 / 3554 B**（数值区可逐位对上，见 §11 P1 记录）。
> 本节原样保留以备追溯——**能比对的窗口只剩"P1 之后 vs P1 之后"**。

必须逐字复刻的细节（这些是"看着无所谓、一比就挂"的地方）：

| # | 细节 | 现状来源 |
|---|---|---|
| 1 | 首行是一个**空行**（`$display("")`），末尾有换行 | `ysyx_26020061.sv:347` |
| 2 | `cycles %0d  insts %0d  IPC %.4f  CPI %.2f` —— **两个空格**分隔 | `:349` |
| 3 | mix 表头 `%10s %10s %8s %12s %10s`，行 `%10s %10d %7.2f%% %12d %10.2f` | `:353,359` |
| 4 | 类名用**枚举名**（`IC_ALU_R`…），**11 行全打**（含 0 行） | `:359` |
| 5 | 区域行**只在非 0 时打**，名字用枚举名（`RG_PMEM`…），缩进 4 空格 + `%-9s` | `:386-389,407-412` |
| 6 | 除法/百分比/均值**都走"分母为 0 返回 0.0"** 的 `perf_div` 语义 | `:324-326` |
| 7 | 百分比是 `100.0 * a / b`（先乘后除，`double`），不是 `a/b*100` | `:360` |
| 8 | 校验行 `  [%s] %s : %0d == %0d`（`PASS`/`FAIL`），**12 行顺序固定** | `:328-331,422-440` |
| 9 | 两条校验用**报告时刻的活信号**（`ifu_valid` / `ifu_bus.Rready`）→ 见 §4.1 的 LIVE 字 | `:424,426` |
| 10 | 报告被打印在 stdout 的**位置**不变（trap 行之前），并且 `perf report saved to <path>` 仍在最后 | `src/Simulator.cpp` |

> **建议的 P0 落地做法**：先把 `Perf::report()` 写成"逐行 `fprintf`、格式串从 RTL 原样抄"，
> 然后以 `dummy-riscv32e-npc.perf` 为基准 `diff`；通过后再把格式改成描述符驱动（P1，文本可变）。

### 6.2 P1：描述符驱动的文本 + JSON

```
==================== NPC performance counters ====================
cycles 2501  insts 558  IPC 0.2231  CPI 4.48
---- IFU ----                          (unit=cycles)
  ar_stall        559   28.77%
  ...
---- consistency checks ----
  [PASS] sum(class) == IFU fire : 558 == 558
```

```json
{ "abi": 1, "isa": "riscv32e", "platform": "npc", "program": "dummy-riscv32e-npc.bin",
  "totals":  { "cycles": 2501, "insts": 558, "ipc": 0.2231, "cpi": 4.48 },
  "counters": {
    "IFU": { "ar_stall": 559, "ar_hs": 559, "r_stall": 0,
             "fetch": 559, "hold_stall": 266, "fire": 558,
             "region": { "RG_PMEM": { "fetch_cnt": 559, "fetch_cyc": 1677 } } },
    "LSU": { "load_cnt": 66, "load_cycle": 198, "...": 0 },
    "TOP": { "cycle": 2501, "gap": 0, "exu_done": 527, "branch_taken": 53 }
  },
  "instruction_mix": [ { "class": "IC_ALU_I", "count": 220, "cycles": 880 }, ... ],
  "derived": { "no_fire_cycles": 1943, "avg_fetch_latency": 3.0 },
  "checks": [ { "name": "sum(class) == IFU fire", "ok": true, "lhs": 558, "rhs": 558 } ] }
```

JSON 里的 `"..."` 省略项必须真写出来（这里为篇幅省略）——**schema 一旦发布就当成对外契约**。

**P2 订正（只加字段，不加顶层键）**：

| 增项 | 键 | 说明 |
|---|---|---|
| 延迟直方图 | `counters.IFU.hist_fetch_b1..b7/ge8`、`counters.LSU.hist_load_b1..b7/ge8` | 桶 `b<n>` = `n` 拍、`ge8` = ≥8 拍；口径是 **AR 握手 → R 返回**的拍数（文本行标 `AR->R`）。**与区域表的"fetch 平均延迟 3.00"不是一个量**：后者把 AR 阶段也算进去了，不标清楚会被当成自相矛盾 |
| ROI 序列 | `series: [{cycle, window, cycles, insts, ipc, cpi, IFU:{…,hist_fetch_*}, LSU:{…,hist_load_*}}]` | `PERF_SNAP=<n>`（>0）时才有；每项是**相对上一窗的增量**，`cycle` 单调递增。默认 `PERF_SNAP=0` → **整个 `series` 键不出现**，schema 与 P1 完全一致（§12 风险 9） |
| 引擎口径 | `derived.engine` | 提交级（引擎侧）与 RTL `fire` 并列给数、**明确标注不同源**（§3.4：差 3 条 / 十几个拍），脚本不要把它当同一口径做减法 |

**v3 订正（IFU 下游改成 Icache；块级只追加 IC）**：

| 增项 | 键 | 说明 |
|---|---|---|
| IFU 语义 | `counters.IFU.req_stall / req_hs / resp_stall`（原名 `ar_stall / ar_hs / r_stall`） | 六态不变、值不变，测的是 **IFU↔Icache 握手**；`hist_fetch` 口径变成 **REQ 握手 → RESP 握手**（含 Icache 命中/缺失），文本行标 `REQ->RESP` |
| IC 块 | `counters.IC.{inst,hit,miss,bypass}_cnt`、`{idle,lookup,ar,r}_cyc`… | 五态 `idle+lookup+ar+r+resp == cycles`；`inst == hit+miss+bypass`；`lookup == hit+miss`；`ar_cyc/r_cyc - (miss+bypass)` = 两段等待拍数 |
| IC 直方图 | `counters.IC.hist_axi_b1..b7/ge8` | 每条 **AXI 事务**（miss + bypass）从 AR 握手到 R 握手的拍数；`Σ桶 == miss + bypass`（bypass 也走后端，故不能只算 miss） |
| IC 在 ROI 里 | `series[].IC:{…,hist_axi_*}` | 与 `IFU`/`LSU` 同级，窗口增量 |
| 派生 | `derived.ic_arb_wait / ic_hit_rate / ic_cbl_share / ic_tmt / ic_tmt_per_kinst / ic_ar_wait / ic_r_wait` | 删掉 `ifu_arb_wait / ifu_down_wait`（IFU 侧现在自己就能拆干净）；`ic_arb_wait` 是**仲裁器被 LSU 抢走**的拍数（`inst_bus.ARvalid && lsu_bus.ARvalid`）；`ic_cbl_share` = 可缓存访问占比（分母**全部取指**，AMAT 只覆盖这一撮） |
| IC-AMAT | `derived.ic_amat / ic_hit_lat / ic_miss_penalty` | **延迟口径**：`amat = hit_lat + miss_rate x miss_pen`；分子 = `cbl_cyc - resp_cbl_cyc + 可缓存访问数`（剔掉 RESP 里等消费端的拍数、每访问只留 1 拍交付），`hit_lat`/`miss_lat` 同式拆分。`bypass` 不参与；`miss == 0` 时 `miss_penalty` 记 0（不记负数）；有 miss 时 `miss_penalty` 直接取 `TMT / miss`，故上式**严格恒等** |
| IC-TMT | `counters.IC.tmt_cyc`、`derived.ic_tmt / ic_tmt_per_kinst` | TMT（Total Miss Time）= 缺失次数 x 缺失代价 = miss 在 `AXI_REQ`/`AXI_RESP` 等后端的拍数：命中走 `LOOKUP->RESP`、缺失多走这两态，差值即"缺失多等的拍"。DSE 里用它替代 IPC 看趋势（`ic_tmt_per_kinst` 消掉程序长度差异）；**只覆盖 miss**，`bypass` 的 AXI 等待不算（那是没得选的路，不是可优化项） |

### 6.3 校验与退出码

- 12 条恒等式**原样搬到 `Perf::run_checks()`**，顺序与名字不变（P0 的文本保真要求）；
  P2 在末尾**追加 2 条**直方图守恒（校验 13/14）；v3 再追加 6 条 IC 块检查组、v3.1 追加 TMT 一条 → **共 21 条**：
  15 `IC 五态 == 总周期`、16 `IC inst == hit+miss+bypass`、17 `IC lookup == hit+miss`、
  18 `IC hist == AXI 事务数（miss+bypass）`、19 `IFU req hs == IC inst`（跨模块，同一次握手两侧各记一次）、
  20 `IC 可缓存 + 直通拍数 == 忙态拍数`（同一批拍的两种分法必须对得上）、
  21 `IC miss 拍数 == miss x 2 + TMT + miss 的 RESP 等消费端拍数`（TMT 把 miss 段再切一刀，必须与 20 相容）。
- **AMAT 口径**（v3）：`AMAT = hit_lat + miss_rate x miss_pen`，分母 = 可缓存访问数（`hit+miss`，**bypass 不进**）；
  分子 = `cbl_cyc - resp_cbl_cyc + 可缓存访问数`：`RESP` 里等 IFU/IDU 收走的拍数不算访问延迟，剔除后每访问再加回 1 拍交付
  （`RESP` 正常只剩交付那一拍时，分子退化为 `cbl_cyc`）。`IFU` 的 `hold_stall` 因此不再污染 AMAT，
  而 `resp_cbl_cyc` 本身成了"下游反压有多重"的观测量。
- **TMT 口径**（v3.1）：`TMT = miss 次数 x 缺失代价`，RTL 直接数 miss 在 `AXI_REQ`/`AXI_RESP` 的拍数
  （`IC_MISS_STALL_CYC`），不用事后拿平均缺失代价去估；`ic_tmt_per_kinst = 1000 x TMT / insts` 是 DSE 里
  替代 IPC 的趋势指标（§6.2 派生表）。`bypass` 的 AXI 等待不计入——它没有命中路径可比，不构成"缺失代价"。
- `run_checks()` **只算不打印**：文本报告、JSON 的 `"checks"`、退出码三处共用同一份判定。
- 全 PASS 才 ok；P0 照旧只打印、**退出码不变**；P1 起 `PERF_CHECK_EXIT=1` 时失败 → 非 0（冒烟 T8 双向验过：
  注入一条失败 → 带开关 rc=1、不带开关 rc=0）。
- 新增校验只允许**追加在末尾**（顺序是文本的一部分；条数本身也是 T8 的断言项，少一条就挂）。

---

## 7. 边界方案对比（为什么是"扁平数值 ABI"）

| | **A. 扁平数值 ABI（本设计采用）** | B. DPI 按名字 publish | C. 继续用层次引用 |
|---|---|---|---|
| RTL 改动 | 序号 + `perf_ctr` 一行 + 顶层接线 | 序号 + 一行 + `final` 里 `perf_publish("ifu.ar_stall", v)` | 无 |
| C++ 改动 | 描述符表 + 索引镜像 | 描述符表（名字即契约，无索引） | 无 |
| 漂移风险 | 有索引镜像，但 ABI 头 + 长度断言兜底 | 几乎没有 | **改名即编译挂** |
| ROI/时间序列 | **天然支持**（随时整块读） | 需额外 `perf_roi_*` DPI | 支持但每点都要手写 |
| 名字字符串 | 只在 C++ | **RTL 里出现字符串** | RTL 里出现格式串 |
| 前置风险 | 低（`gpr[]` 已验证同机制） | 需先小样验证"Verilator `final` 里调 DPI" | — |
| 引擎抽象性 | 好（引擎只见 `uint64_t*`） | 好 | **差**（引擎要懂层次） |

**选 A**：ROI/时间序列/直方图是既定需求，数值数组天然满足；且不在 RTL 里引入名字字符串。
B 保留为**备选**：若将来"指标增删频繁到连索引都懒得同步"，再切 B（它的名字契约确实更省心）。

---

## 8. 扩展性剧本（把"怕改 RTL"变成"抄一行"）

| 场景 | 需要改的地方 | 不需要改的地方 |
|---|---|---|
| **加一个标量指标**（如 IFU 的 `r_bubble`） | ① `perf_pkg.sv` 加一个序号（+1 并调 `PERF_ABI_VERSION`）② 目标模块加一行 `perf_ctr` ③ `Perf.hpp` 镜像 3 行 ④ 描述符表加一行 | 报告/JSON/校验的渲染代码；`IDut`；引擎 |
| **加一整个模块块**（如新增 BPU） | ① `perf_pkg.sv` 加 `BPU_BASE/BPU_NR_CNT` ② 新模块 `perf_blk` 端口 ③ 顶层两行配对 ④ C++ 镜像 + 描述符 | 既有块的索引（**前提：新块加在末尾**，见下） |
| **模块改名** | 只改顶层实例化 | C++（描述符里的 `module` 是**逻辑名**，不是 SV 模块名） |
| **模块拆成两个** | 两个 `perf_blk` 端口 + 顶层配对；C++ 描述符里换 `module` 逻辑名 | 报告/JSON/校验 |
| **换平台（4↔8 区域）** | `PERF_SOC` 分支（已在 `perf_pkg.sv` 一处） | 描述符表（由名字表生成） |
| **删一个指标** | 4 处同"加"的逆向 | — |

**一条硬规矩**：**新块只能加在末尾**（否则全局索引平移，等于重排所有计数器的编号）。
真要在中间插一块，就必须 `PERF_ABI_VERSION++`，让 C++ 立刻发现而不是静默错位。

---

## 9. 代码改动清单（文件级）

| 文件 | 改动 | 阶段 |
|---|---|---|
| `npc/vsrc/core/perf_pkg.sv` | **新增**：ABI 头、区域枚举/函数（从 `defs_pkg.sv` 迁入）、`inst_class_e`、块序号、`PERF_NR_CNT` | P0 |
| `npc/vsrc/core/perf_ctr.sv` | **新增**：计数原语 | P0 |
| `npc/vsrc/core/ysyx_26020061.sv` | 删 `final`/`$display`/`perf_check`/`perf_div`/跨模块引用；计数器改用 `perf_ctr`；加 `perf_flat` + 聚合；IFU/LSU 实例化加 `perf_blk` 端口 | P0 |
| `npc/vsrc/core/IFU.sv` / `LSU.sv` | 计数器改 `perf_ctr`；加 `perf_blk` 输出端口；`import`/端口/计数器段**双锁**（`PERF`+`VERILATOR`，见 §4.5） | P0 |
| `simenv/include/defs_pkg.sv` | 删 `:109-145` 的 `PERF` 块（已迁走） | P0 |
| `simenv/include/core/IDut.hpp` | 加 `perf_count()` / `read_perf()` | P0 |
| `simenv/src/platform/{npc,SoC}.cpp` | 实现上面两个 | P0 |
| `simenv/include/core/Perf.hpp` / `src/core/Perf.cpp` | **新增**：`Perf` 类 + `perfx` 镜像 + 描述符表 | P0 |
| `simenv/include/Simlator.hpp` / `src/Simulator.cpp` | 加 `Perf perf;`；`perf_report()` 改用 `Perf`；删 `dup2` | P0 |
| `simenv/include/core/Config.hpp` | 加 `PerfConfig`（`PERF_JSON`/`PERF_DETAIL`/`PERF_SNAP`/`PERF_CHECK_EXIT`） | P1 |
| `simenv/src/core/observers.cpp` + 新 `src/monitor/perf.cpp` | `PerfObserver` 工厂（提交级派生） | P1 |
| `simenv/tests/run_smoke.sh` | 加 perf 相关断言（T8：校验无 FAIL；`PERF_JSON` 可解析） | P1 |
| `simenv/tools/perf_plot.py` | **新增**：读 JSON 画图 | P2 |

---

## 10. 不做的事（反模式清单）

1. **不在 RTL 里做格式化**：`%7.2f%%`、列宽、除零策略一律不许再出现在 `.sv` 里。
2. **不把名字放进 RTL**（不选方案 B 的"字符串进 RTL"）。
3. **不新增 `IDut` 方法**（已在 10 个方法的预算上限；要加只能加 `perf_flat` 的字）。
4. **不引入 JSON 库**：schema 固定、层数浅，手写序列化（转义规则限定：名字全是 `[A-Za-z0-9_]`）。
5. **不在引擎里写每拍 perf 代码**：P0 的 `Perf` 只在 `perf_report()` 被调；P1 的提交级派生走 `PerfObserver`。
6. **不为"形式统一"硬造空观察者**（沿用 Trace 设计 §1.2 的结论）。
7. **不做"perf 与 statistic 口径归一"以外的新语义**：P0/P1 的数字**一个都不许变**。
8. **不保留双轨**：`final` 块删干净，不留 `ifdef` 切换回旧实现。

---

## 11. 实施顺序与验收判据

> 纪律（`workflow` 规则）：**只在阶段收尾跑一次完整回归**；阶段内 `make` 通过即可。
> 阶段收尾固定动作：三处 `make` 0 warning → 冒烟 → 对拍 → 更新文档 → **提交三件套交用户点头**。

### P0 —— 纯结构搬家（输出逐字节不变）

| 步 | 内容 | 自检 |
|---|---|---|
| P0.0 | **小样先验**：写个 5 行的 `perf_ctr` + 一个 `output logic [63:0] x [N]` 端口 + 一个 `public_flat_rd` 的 `perf_flat`，`verilator --lint-only` 过一遍 | 确认 unpacked array 端口可用（否则走 §4.3 的 packed 退化） |
| P0.1 | 加 `perf_pkg.sv` / `perf_ctr.sv`；IFU/LSU 计数器换 `perf_ctr`、加 `perf_blk` 端口 | `make ARCH=riscv32e-npc` 过 |
| P0.2 | 顶层：聚合 `perf_flat`、TOP 块计数器用 `perf_ctr`、**删 `final`/`perf_div`/`perf_check`** | 同上 |
| P0.3 | `defs_pkg.sv` 删 `PERF` 块；perf 段统一**双锁**（`PERF`+`VERILATOR`，含 `import` 与端口） | 同上 |
| P0.4 | `IDut` 加两方法 + 两个适配器实现 | 两平台都过 |
| P0.5 | `Perf` 类 + `perfx` 镜像 + 描述符表；`report()` **逐行复刻**（§6.1 清单）+ `check()` 12 条 | 单跑 `npc/build/npc/sim_TopNPC`（最小复现） |
| P0.6 | `perf_report()` 改用 `Perf`；删 `dup2` | — |
| P0.7 | 守卫评审纠正（2026-10-05）：只留 `PERF` 是回退 → 顶层/包/原语/`import`/端口**补齐第二把锁** | 三处 `make` 0 warning + 黄金样本仍逐字节一致 + `PERF=0` 无报告 |

**P0 验收（缺一不可）**

1. 三处 `make`：`build/npc`、`build/SoC`、`build/npc-noperf-itrace` → `warning:` 计数 **0**。
2. **黄金样本比对**：`PERF_FILE=/tmp/x.perf` 跑 dummy → `diff /tmp/x.perf dummy-riscv32e-npc.perf` **逐字节一致**（48 行/2579 B）。
3. 冒烟：`simenv/tests/run_smoke.sh --build` → `PASS=14 FAIL=0`。
4. **12 例对拍**（npc/SoC × dummy/sum/fib/crc32/mersenne/prime）：归一化（ANSI / `Log` 前缀 / 堆地址 / `Build time` / perf 路径）后 **stdout 逐字节一致**；**perf 内容必须逐字节一致**。
5. 平台差异：SoC 的 dummy 也要产出**同一套结构**的报告（区域行会多出 `RG_*`，属预期）。

**P0 完成记录（2026-10-05）**

| 验收项 | 结果 | 证据 |
|---|---|---|
| P0.0 小样先验 | ✓ `output logic [63:0] x [N]` 端口可用；`public_flat_rd` 的数组出 `VlUnpacked<QData,N>` 成员（`.size()`/`[i]` 都行）→ **不必**退化成 packed 2D | `verilator --lint-only` + `-cc` 小样 |
| 三处 `make` | ✓ 0 warning；`build/npc`(PERF=1)、`build/SoC`(PERF=1)、`build/npc-noperf-itrace-diff`(PERF=0/ITRACE=1/DIFFTEST=1) | `grep -ci warning` 全为 0 |
| 黄金样本 | ✓ **逐字节一致**：48 行 / 2579 B，`diff` 为空 | `PERF_FILE=/tmp/x.perf … --batch dummy-riscv32e-npc.bin` |
| 冒烟 | ✓ `PASS=4 FAIL=0`（T2 / T7 / npc-dummy / soc-dummy）。sum、fib、crc32、mersenne、prime 的镜像本机不存在 → 那 10 条 SKIP（与本次改动无关的环境限制） | `bash simenv/tests/run_smoke.sh` |
| SoC 8 区域镜像 | ✓ 报告 53 行、12 条校验全 PASS、`RG_SRAM/RG_FLASH/RG_SDRAM` 正常（ABI + 长度断言走的就是这条路） | `--batch dummy-riscv32e-SoC.bin` |
| 守卫评审纠正（双锁） | ✓ 三处 `make` 仍 0 warning；黄金样本仍 **48 行/2579 B 逐字节一致**；SoC 12 条校验全 PASS；`PERF=0` 无报告/无文件/GOOD trap | 2026-10-05 修订后重跑，见 §4.5 / 决策 #13 |
| 12 例对拍 | ⏳ 待补：需要 sum/fib/… 镜像 + 基线树（本机缺镜像；且工作区带着用户未提交改动，需用户确认基线口径） | — |

### P1 —— 数据驱动（**文本会变，需一次显式重基线**）

| 步 | 内容 |
|---|---|
| P1.1 | `report()` 改成描述符驱动；`PERF_DETAIL=0/1/2` |
| P1.2 | `dump_json()` + `PERF_JSON=1`（写入 `<PERF_FILE>.json`） |
| P1.3 | `PerfObserver`（`src/monitor/perf.cpp` + 工厂）承接提交级派生 |
| P1.4 | `PERF_CHECK_EXIT=1` → 校验失败非 0；冒烟加 T8（报告里无 `[FAIL]`） |
| P1.5 | 新格式冻结为基线，**更新 §6.1 的黄金样本**（新的 `.perf` 样本入库），并在 README/refactor-history 记录"这次是有意的格式变更" |

**P1 验收**：冒烟 `PASS=15`（比 P0 多 T8）；12 例的 **trap 判定 + 所有数值**不变（只有排版变）；
JSON 能被 `python3 -m json.tool` 解析；`PERF_DETAIL=0` 能在 10 行内给出总览。

**P1 完成记录（2026-10-05）**

| 验收项 | 结果 | 证据 |
|---|---|---|
| P1.1 描述符驱动 + 三档 detail | ✓ 实测同一镜像：`PERF_DETAIL=0` → **5 行**（表头/总览/`checks 14/14 PASS`/收尾）；`1`（默认）→ **73 行**分模块（零行省略）；`2` → **180 行**（零行也打出 + `raw counters (flat ABI, abi=2, n=87)` 逐字段） | `/tmp/pd0.perf` / `/tmp/pd1.perf` / `/tmp/pd2.perf` |
| P1.2 `dump_json` | ✓ `PERF_JSON=1` → `<PERF_FILE>.json`；`python3 -m json.tool` 通过；顶层键 `abi/isa/platform/program/totals/counters/instruction_mix/derived/checks` | `/tmp/t8a.perf.json` |
| P1.3 `PerfObserver` | ✓ `src/monitor/perf.cpp`（`on_cycle` 采快照 / `on_commit` 记提交），`make_perf_observer` 排在 `src/core/observers.cpp` 最后 | T7 的工厂清单已含它 |
| P1.4 `PERF_CHECK_EXIT` | ✓ **双向验过**：注入一条失败 → `PERF_CHECK_EXIT=1` rc=1、不给则 rc=0（报告照打、`[FAIL]` 照显） | `/tmp/n1.log`（rc=1）、`/tmp/n2.log`（rc=0） |
| 冒烟 T8 | ✓ 新检查入 `run_smoke.sh`：14 条恒等式全 PASS + JSON 解析/键齐 + `PERF_SNAP=0` 无 `series` + `PERF_CHECK_EXIT=1` rc=0；**负向也验过**（注入失败 → T8 报 13/1 并 FAIL） | `bash simenv/tests/run_smoke.sh --build` |
| **数值不变**（P1 的第一验收项） | ✓ 用 **P0 时代那份镜像**跑新代码，数值与 P0 记录逐位相同：`cycles 2501  insts 558  IPC 0.2231  CPI 4.48`、`ar_stall/ar_hs/fetch 559`、`hold_stall 266`、`load_cnt 66`、`store_cnt 67` | `/tmp/t8a.perf`（17:06 那次运行） |
| 镜像口径变化（**不是 RTL 回归**） | ⚠️ 本机 `dummy-riscv32e-npc.bin` 被 `make -C am-kernels/tests/cpu-tests ARCH=riscv32e-npc` 重建（该流程**不替换 `MAINARGS` 占位串**，同 refactor-history §12.4）→ dummy 打印占位长串，当前镜像 `cycles 6177  insts 1363  CPI 4.53`。**trap 判定与 14 条恒等式在两种镜像上都全 PASS** | 新 `.bin` 与由 10-04 那份 `.elf` 反出来的 `.bin` `cmp` 一致 |
| P1.5 文本重基线 | ✓ 一次性重基线：`dummy-riscv32e-npc.perf` **48 行 / 2579 B → 73 行 / 3554 B**（描述符排版 + 派生行 + 直方图行）；数值逐位可对上（数值本身变只是因为上面那条镜像口径变化） | `diff /tmp/golden-p0.perf <新样本>` |
| P1.5 "样本入库" | ⏳ **未入库**：样本落在 `am-kernels/.../build/`（该目录被 `am-kernels/.gitignore` 忽略，本仓无法收编）。要冻结成可提交的基线，建议挪到 `simenv/tests/golden/`——等你点头 | `git check-ignore -v` |

### P2 —— 增值

| 步 | 内容 |
|---|---|
| P2.1 | ROI 周期快照（`PERF_SNAP=<cycles>`）→ JSON 里出 `"series":[{"cycle":..,"IFU":{..}}]` |
| P2.2 | 延迟直方图（IFU/LSU 各一组 bucket，按 §4.1 的方式再加一块） |
| P2.3 | `simenv/tools/perf_plot.py`：读 JSON 出 CPI 曲线 / 延迟直方图 / 模块占饼图 |
| P2.4 | **口径归一**（可选）：把 RTL 计数改成"引擎释放复位后才计数"，消除 §3.4 的 16 拍/3 条差异 → **显式重基线**并在本文档记录 |

**P2 验收**：文档 + 一组示例图；口径归一若做，需在 `refactor-history.md` 里写明"数值变更原因与新旧差值"。

**P2 完成记录（2026-10-05）**

| 验收项 | 结果 | 证据 |
|---|---|---|
| P2.1 ROI 快照 | ✓ `PERF_SNAP=250` → `series` **24 窗**（`@cycle 250 … 6000`，`cycle` 单调递增、逐窗增量）；`PERF_SNAP=0`（默认）**无 `series` 键**；文本端同时多一段 `---- ROIs (window = 250 cycles, deltas) ----` | `/tmp/e8s.perf(.json)`、`/tmp/e8.json` |
| P2.2 延迟直方图 | ✓ ABI **v2**（追加 16 字，`PERF_NR_CNT=87`）；`IFU`/`LSU` 各 8 桶（`b1..b7` / `ge8`）；口径 = **AR 握手 → R 返回**；无延迟模型的 dummy 全落 `b1`（IFU 1364、LSU 180）。**平均延迟 3.00 与桶里的 1.00 不是同一量**（前者含 AR 阶段），故文本标 `AR->R` | `python3 -c` 读 `/tmp/e8.json`；文本 `IFU AR->R  n 1364  avg 1.00` |
| P2.2 守恒校验 | ✓ 新增校验 **13/14**：`Σ桶 == IFU_FETCH` / `== LSU_LOAD_CNT`（`1364==1364`、`180==180`）→ 14 条全 PASS | `/tmp/e8.perf` 第 71/72 行 |
| P2 跨用例验证 | ✓ npc 6 例 + SoC 5 例逐个带 `PERF_CHECK_EXIT=1` 跑 → **rc=0、各 14 PASS / 0 FAIL**（真实程序里也守恒，不只是 dummy） | `/tmp/pv_npc.txt`、`/tmp/pv_soc.txt` |
| P2.3 绘图脚本 | ⏳ **未做**：JSON 已是绘图所需形状（`totals/series/counters.hist_*`），脚本随时可加；本阶段没做，避免夹带未验收的新工具 | — |
| P2.4 口径归一 | ⏳ **未做**：引擎与 RTL 仍差 3 条（新镜像 `commits 1360` vs `rtl_fire 1363`）；已把它并排写进 `derived.engine` 并标注"不同源"，**做归一必须先显式重基线** | `derived.engine` 字段 |
| 冒烟 | ✓ `PASS=15 FAIL=0`（T6/T2/T7/T8 + npc 6 例 + SoC 5 例；SoC 的 crc32 仍按 P0 记录排除） | `bash simenv/tests/run_smoke.sh --build`（`/tmp/smoke.log`） |
| 三处 `make` | ✓ 均 0 warning：`build/npc`(PERF=1)、`build/SoC`(PERF=1)、`build/npc-noperf`(PERF=0) | `grep -ci warning` 全为 0 |

**v3 完成记录（2026-10-23，IFU 下游改成 Icache）**

| 验收项 | 结果 | 证据 |
|---|---|---|
| ABI | ✓ `abi=3`；`PERF_NR_CNT` npc **110** / SoC **134**（IC 块 +23 = 15 标量 + 8 桶） | `raw counters (flat ABI, abi=3, n=110 / n=134)` |
| IFU 语义 | ✓ 六态值不变，只把 `bus.ARready/bus.Rvalid` 换成 `icache_req_ready/icache_resp_valid`（原写法是**死引用**，`PERF=1` 根本编不过）；`TOP_IFU_ARB_WAIT` 判定由 `inst_bus.ARvalid && !cpu_bus.ARvalid`（恒 0）改为 `inst_bus.ARvalid && lsu_bus.ARvalid`，索引名改 `TOP_IC_ARB_WAIT` | `IFU.sv:88-99`、`ysyx_26020061.sv:337` |
| 恒等式 | ✓ npc dummy / SoC dummy 均 **20 PASS / 0 FAIL**（含新增 15~20） | `/tmp/new_npc.perf`、`/tmp/new_soc.perf` |
| IFU↔IC 握手 | ✓ `ifu_ready` 由 `IDLE` 改 `WAIT_RD`（原写法让 Icache 在 `RESP` 空等 2 拍）：`resp_cyc` 变成 **1 拍/访问**（npc 558/559、SoC 19615/19615）；`IFU req_stall` 19615 → **0**；SoC dummy cycles 1216804 → **1198345**（-1.5%）、CPI 62.03 → **61.09** | `---- IFU ----` / `---- IC ----` 段 |
| IC 口径自检 | ✓ npc：`inst 559 = bypass 559`（PC 在 0x8000_0000，当时 `cacheable` 只认 0x2/0x3 ⇒ **全直通**，hit/miss 必然 0）；SoC：`lookup 1092 = hit 1065 + miss 27`，`Σ桶 18551 = miss + bypass` | 两处 `---- IC ----` 段 |
| 负向 | ✓ `kAbiVersion` 回退成 2 再跑 → `perf ABI mismatch: RTL(abi=3,n=104) vs C++(abi=2,n=104)` + `Assert` abort（rc=134） | `/tmp/perf_neg.log` |
| JSON | ✓ `counters.IC.hist_axi` 在、`series[].IC.hist_axi_*` 逐窗递增、`derived.ic_*` 十键齐（含 AMAT 三分量 + `ic_cbl_share` + `ic_tmt/ic_tmt_per_kinst`） | `PERF_JSON=1 PERF_SNAP=250` 后用 `json.load` 读回 |
| TMT | ✓ npc 全直通 → `TMT 0`、`ic_tmt 0`；SoC dummy / microbench 的 `TMT == miss x miss-pen`（microbench：`30672 = 27 x 1136.00`），恒等式 21 PASS | `/tmp/new_soc.perf`、`/tmp/new_mb.perf` |
| 冒烟 T8 | ✓ 断言条数 14 → **21**（`run_smoke.sh`），`abi` 断言仍 3（TMT 追加在块末尾、既有索引未动），series 结构断言加 `IC` | `simenv/tests/run_smoke.sh` |


---

## 12. 风险与坑

| # | 风险 | 处置 |
|---|---|---|
| 1 | **P0 的文本不一致**（本位面最大的风险） | §6.1 的 10 条保真清单 + 黄金样本 `diff` 作为第一道闸；**先 diff 再谈重构** |
| 2 | `output logic [63:0] x [N]` 端口 Verilator 不支持 | P0.0 小样先验；退化到 packed 2D 端口（边界不变） |
| 3 | `public_flat_rd` 的数组 `.size()` 拿不到 | 退化为 Makefile 注入 `-DPERF_NR_CNT=<n>` 的编译期常量（已验证 `gpr[]` 可用，风险低） |
| 4 | **索引镜像漂移**（RTL/C++ 各改一半） | ABI 头 + 长度断言（§5.4）；`PERF_ABI_VERSION++` 的纪律写进 `perf_pkg.sv` 注释 |
| 5 | 报告打印**时机**改变导致 stdout 顺序变化 | `perf_report()` 的四处调用点不动；`report_trace_at_exit()` 仍在最后 |
| 6 | SoC 平台 `PERF_NR_REGION=8` 让数组变长，索引平移 | 块基址用 `localparam` 推导（C++ 侧同构），**不写死绝对数字** |
| 7 | `perf_ctr` 例化过多影响 Verilator 编译时间 | 首轮只有 ~70~95 个实例；若变慢，退化为 `PERF_COUNT` 宏 |
| 8 | P1 改文本 = 打破 12 例对拍基线 | P1 明确"一次显式重基线"，并把**数值不变**作为验收项（§11 P1） |
| 9 | ROI 快照会改变"单点采样"语义 | 只在 `PERF_SNAP>0` 时启用；默认 0 = 行为与 P1 完全一致 |
| 10 | 分支预测/流水线变深后，IFU 六态不再"恰好六类" | 加块 + 加校验；**六态恒等式那条校验会先 FAIL**，正是"早失败"的价值 |

---

## 13. 决策表（2026-10-05）

| # | 决策 | 状态 |
|---|---|---|
| 1 | 采集留 RTL、模型/派生/报告/校验进 C++（**不是二选一**） | **已定** |
| 2 | 旧实现（`final`/`$display`/`perf_check`/跨模块引用/`dup2`）**整体删除**，不留双轨 | **已定** |
| 3 | P0 先保留 `dut->final()` 调用（RTL 无 `final` 块后等于空转），P1 再决定退休 | **已定**：P1 决定**保留**——`grep -c` 实测两平台 RTL 的 `final` 块为 0（就是空调用），删它只换来动 `IDut` 接口，收益 0 |
| 4 | 索引镜像**先人工同步 + 三道防线**，不上生成脚本 | **已定**（P0 已实现三道防线） |
| 5 | 边界用**扁平数值 ABI + 2 字自描述头**（不用 DPI publish、不用 packed struct） | **已定** |
| 6 | §3.4 的"两套 cycles 口径"**P0/P1 不动**，修它放 P2 并显式重基线 | **已定**（P0 逐字节对拍正是靠它） |
| 7 | 类 mix 的**计数**留 RTL（写入地址=编码），类名/占比/均值在 C++ | **已定** |
| 8 | 两条用活信号的校验 → 导出 `TOP_LIVE_IFU_VALID/IFU_RREADY` 两个字 | **已定** |
| 9 | JSON 键用**按模块嵌套**（`counters.IFU.ar_stall`），扁平点号不做 | **已定** |
| 10 | 默认详细度 `PERF_DETAIL=1`（分模块），逐计数器要显式 `=2` | **已定** |

**P0 落地时（2026-10-05）新增的两条实现约束**（都由实测逼出来，见 §11/§15）：

| # | 决策 | 理由 |
|---|---|---|
| 11 | `perf_pkg.sv` 必须由 Makefile 显式排到所有模块文件**之前** | Verilator 按命令行顺序解析，`find \| sort` 会把它排在 `IFU.sv`/`LSU.sv` 之后 → import 报错 |
| 12 | `perf_flat` **只允许一个驱动**（顶层聚合 `always_comb`）；各块写自己的数组 | 同一 unpacked array 被多处驱动时 Verilator 静默合并，C++ 侧读到 0（踩过一次） |
| 13 | perf 段守卫 = **双锁**：`` `ifdef PERF``（要不要统计）+ `` `ifdef VERILATOR``（只准仿真存在），**推翻**"删掉冗余 `VERILATOR`"的旧判断 | **已定**。只留 `PERF` 时，误 `-DPERF` 的综合/上板流程会把 ~69 个 64 位计数器读进综合；`VERILATOR` 是综合器永不为真的锁。见 §4.5 |

---

## 14. 附：工业界参考（本设计取哪一条）

| 参考 | 它的做法 | 本设计取了什么 |
|---|---|---|
| **gem5 `Stats`** | 计数器声明在 SimObject 里，`Stats::Text/JSON` 两种 visitor 输出；组名 `system.cpu.icache::total` | 描述符表 + 多 visitor（`report()` / `dump_json()`），"一个数据源、多种呈现" |
| **硬件 PMU（x86/RISC-V `mhpmcounter*`）** | 计数器在核内，软件只读"事件编码 → 计数" | **采集留 RTL**；RTL 不出现名字与格式 |
| **总线 monitor VIP** | 在总线上采事件，出覆盖率报告 | IFU/LSU 的区域×延迟统计（`fetch_region_cnt/cycle`） |
| **`bpftrace` / `perf stat`** | 运行期可选择要哪些事件、输出机器可读 | `PERF_DETAIL` / `PERF_JSON` 运行期开关 |
| **COCO 五原则（结构对应：仪表化/呈现分离）** | — | §1 的三个判断 |

**与本仓库既有范式的关系**：`Tracer`（机制类，引擎值成员）+ 观察者（每拍语义）+
平台适配器（唯一碰 Verilator 的地方）——`Perf` **完全照搬这三条**，只是"数据来源"从
"engines 自己算"换成"从 RTL 的 `perf_flat` 读"。

---

## 15. 附：本轮的调研证据（可复核）

| 事实 | 命令 / 出处 |
|---|---|
| 报告 48 行 2579 B，首尾都是 `\n` | `wc -lc`、`od -c`（`dummy-riscv32e-npc.perf`） |
| 同一次运行两个 cycles/insts 不一致（2501/558 vs 2485/555） | 单跑 `simenv/build/npc/sim_TopNPC --batch <dummy.bin>` |
| 复位保持 15 拍，后半段 rst_n 已释放 | `simenv/include/core/IDut.hpp:15`、`src/platform/npc.cpp:64-69` |
| `statistic.cycle_nr` 在 `step()` 里 `++`，退休才 `inst_nr++` | `src/Simulator.cpp:209-234` |
| 报告触发点在 `print_trap_state` / 看门狗 / 信号 / atexit | `src/monitor/monitor.cpp:45,66`、`src/Simulator.cpp` |
| 冒烟不比 perf 文本，只判 trap | `simenv/tests/run_smoke.sh:159-171` |
| 12 例对拍要求 perf 内容逐字节一致 | `simenv/docs/refactor-history.md:254` |
| `perf_pkg.sv` 放 `npc/vsrc/core/` 会被自动收录 | `simenv/Makefile:141` |
| **P0 实测①**：`find \| sort` 会把 `perf_pkg.sv` 排在 `IFU.sv/LSU.sv` 之后 → Verilator 报 `Reference to 'perf_region_e' before declaration`；package 必须由 Makefile 置顶 | `make ARCH=riscv32e-npc PERF=1` 报错日志 |
| **P0 实测②**：同一个 unpacked array 被多处驱动时 Verilator 静默合并 → 顶层 TOP 块读到 0；改成"各块写自己的数组 + 顶层单一 `always_comb` 聚合"后正确 | 重构前 `/tmp/x.perf` 的 `cycles 0` vs 重构后逐字节一致 |
| **P0 实测③**：黄金样本复刻通过——48 行 / 2579 B、首尾 `\n`、`diff` 为空 | `diff /tmp/x.perf dummy-riscv32e-npc.perf` |
| **P0 实测④**：SoC 报告 53 行、12 条校验全 PASS、区域名 `RG_SRAM/RG_FLASH/RG_SDRAM` | `PERF_FILE=/tmp/s.perf build/SoC/sim_ysyxSoCFull --batch dummy-riscv32e-SoC.bin` |
| **P0 实测⑤**：**`VERILATOR` 这把锁不能删**。只留 `PERF` 时，perf 段在 RTL 里"无条件存在"（顶层聚合甚至连 `PERF` 都没加）；综合/上板流程若误 `-DPERF`，会真的例化 ~69 个 64 位计数器（顶层 31 字里 2 条是活信号）。双锁恢复后：无 `PERF`/非 Verilator 时**连 package、端口、聚合都不存在** | 用户评审指出；`grep -n ifdef/endif` 逐文件配平 + 三处 make 0 warning |
| **P0 实测⑥**：双锁恢复后的回归 —— npc/SoC/`PERF=0` 三处 `make` 均 0 warning；黄金样本仍 **48 行/2579 B 逐字节一致**；SoC 12 条校验全 PASS；`PERF=0` 无报告、无 `.perf`、GOOD trap | 2026-10-05 修订后实测 |
| `IDut` 现有 8 方法（上限 10） | `simenv/include/core/IDut.hpp:38-64` |
| `gpr[]` 用 `DUT_TOP_SIG(...)[i]` 读 unpacked array | `src/platform/npc.cpp:47` |

