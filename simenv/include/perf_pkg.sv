// =============================================================================
// perf_pkg.sv —— 性能计数器的**唯一索引真相源**
// -----------------------------------------------------------------------------
// RTL 只保证"索引顺序"；名字/单位/呈现/校验全在 C++（simenv/src/core/Perf.cpp）。
// =============================================================================
`ifndef PERF_PKG_SV
`define PERF_PKG_SV

// 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在（综合器不会定义它）。
// 两把锁任一关闭，本包为空 —— 综合侧连"有这么个文件"都看不出来。见 docs/Perf_design.md §13 决策 #13。
`ifdef PERF
`ifdef VERILATOR

package perf_pkg;

    // ---- 自描述头：C++ 一次读回就能校验 ABI 与长度 ----
    // 纪律：**任何**索引/长度变化都要 +1（C++ 侧 core/Perf.hpp 的 kAbiVersion 同步改），
    // 让漂移在报告期当场 Assert，而不是印出静悄悄错位的数字（§5.4）。
    // v2 = P2.2 追加 HIST 块（延迟直方图，见文件末尾）。
    localparam int PERF_ABI_VERSION = 2;
    localparam int PERF_HDR_WORDS   = 2;   // perf_flat[0]=ABI, perf_flat[1]=PERF_NR_CNT

    // ---- 访问地址的存储区域（原 defs_pkg.sv 的 PERF 段迁入：平台差异只在这一处）----
`ifdef PERF_SOC
    localparam int PERF_NR_REGION = 8;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_SRAM, RG_MROM, RG_FLASH, RG_PSRAM, RG_SDRAM, RG_CLINT, RG_MMIO, RG_OTHER
    } perf_region_e;

    function automatic perf_region_e perf_region(input logic [31:0] addr);
        // CLINT 落在 UART 的 4KB 窗口内，必须先于 MMIO 判断
        if      (addr inside {[32'h0f00_0000 : 32'h0f00_1fff]}) return RG_SRAM;
        else if (addr inside {[32'h2000_0000 : 32'h2000_0fff]}) return RG_MROM;
        else if (addr inside {[32'h3000_0000 : 32'h3fff_ffff]}) return RG_FLASH;
        else if (addr inside {[32'h8000_0000 : 32'h803f_ffff]}) return RG_PSRAM;
        else if (addr inside {[32'ha000_0000 : 32'ha7ff_ffff]}) return RG_SDRAM;
        else if (addr inside {[32'h1000_0048 : 32'h1000_004f]}) return RG_CLINT;
        else if (addr inside {[32'h1000_0000 : 32'h1001_1fff],
                              [32'h2100_0000 : 32'h211f_ffff]}) return RG_MMIO;
        else return RG_OTHER;
    endfunction
`else
    // NPC 仿真壳：Xbar 只挂 PMEM 与 UART，CLINT 在核内
    localparam int PERF_NR_REGION = 4;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_PMEM, RG_UART, RG_CLINT, RG_OTHER
    } perf_region_e;

    function automatic perf_region_e perf_region(input logic [31:0] addr);
        if      (addr inside {[32'h8000_0000 : 32'h87ff_ffff]}) return RG_PMEM;
        else if (addr inside {[32'h1000_0048 : 32'h1000_004f]}) return RG_CLINT;
        else if (addr inside {[32'h1000_0000 : 32'h1000_0004]}) return RG_UART;
        else return RG_OTHER;
    endfunction
`endif

    // ---- 指令分类：留在 RTL 是因为它是"计数器写入地址"的编码（属采集，不是派生）----
    localparam int PERF_NR_ICLASS = 11;
    typedef enum logic [3:0] {
        IC_ALU_R, IC_ALU_I, IC_UPPER, IC_LOAD, IC_STORE, IC_BRANCH,
        IC_JAL, IC_JALR, IC_CSR, IC_SYSTEM, IC_OTHER
    } inst_class_e;

    function automatic inst_class_e inst_class(input logic [31:0] inst);
        case (inst[6:0])
            7'b0110011:             return IC_ALU_R;
            7'b0010011:             return IC_ALU_I;
            7'b0110111, 7'b0010111: return IC_UPPER;   // LUI / AUIPC
            7'b0000011:             return IC_LOAD;
            7'b0100011:             return IC_STORE;
            7'b1100011:             return IC_BRANCH;
            7'b1101111:             return IC_JAL;
            7'b1100111:             return IC_JALR;
            7'b1110011:             return (inst[14:12] != 3'b000) ? IC_CSR : IC_SYSTEM;
            default:                return IC_OTHER;
        endcase
    endfunction

    // ---- 块内序号 + 块基址：块的顺序就是 perf_flat 的顺序（新块只能加在末尾）----
    localparam int HDR_ABI = 0, HDR_NR = 1;

    localparam int IFU_BASE = PERF_HDR_WORDS;
    localparam int IFU_AR_STALL = 0, IFU_AR_HS = 1, IFU_R_STALL = 2,
                   IFU_FETCH = 3, IFU_HOLD_STALL = 4, IFU_FIRE = 5,
                   IFU_RGN_CNT = 6,                  IFU_RGN_CYC = 6 + PERF_NR_REGION,
                   IFU_NR_CNT  = 6 + 2*PERF_NR_REGION;

    localparam int LSU_BASE = IFU_BASE + IFU_NR_CNT;
    localparam int LSU_LOAD_CNT = 0, LSU_LOAD_CYC = 1, LSU_AR_STALL = 2, LSU_R_STALL = 3,
                   LSU_STORE_CNT = 4, LSU_STORE_CYC = 5, LSU_AW_W_CYC = 6, LSU_B_STALL = 7,
                   LSU_LD_RGN_CNT = 8,                    LSU_LD_RGN_CYC = 8 +   PERF_NR_REGION,
                   LSU_ST_RGN_CNT = 8 + 2*PERF_NR_REGION, LSU_ST_RGN_CYC = 8 + 3*PERF_NR_REGION,
                   LSU_NR_CNT = 8 + 4*PERF_NR_REGION;

    localparam int TOP_BASE = LSU_BASE + LSU_NR_CNT;
    localparam int TOP_CYCLE = 0, TOP_GAP = 1, TOP_EXU_DONE = 2, TOP_BRANCH_TAKEN = 3,
                   TOP_IFU_ARB_WAIT = 4, TOP_LSU_RD_ARB_WAIT = 5, TOP_LSU_WR_ARB_WAIT = 6,
                   TOP_CLASS_CNT = 7, TOP_CLASS_CYC = 7 + PERF_NR_ICLASS,
                   // 报告时刻的活信号（现有两条校验要用，见 §4.1）
                   TOP_LIVE_IFU_VALID  = 7 + 2*PERF_NR_ICLASS,
                   TOP_LIVE_IFU_RREADY = 8 + 2*PERF_NR_ICLASS,
                   TOP_NR_CNT = 9 + 2*PERF_NR_ICLASS;

    // HIST：访问延迟直方图（P2.2）。**追加在末尾**，既有块的索引一个都不动（§8 的硬规矩）。
    // 桶语义：桶 b 记「延迟 == b+1 拍」的次数，末桶（b=7）记「>= 8 拍」。采集在 IFU/LSU 内
    // （各自 AR 握手 → R 回来），顶层只搬两段。
    localparam int HIST_BASE      = TOP_BASE + TOP_NR_CNT;
    localparam int HIST_NR_BUCKET = 8;
    localparam int HIST_IFU_FETCH = HIST_BASE;                    // IFU 取指延迟
    localparam int HIST_LSU_LOAD  = HIST_BASE + HIST_NR_BUCKET;   // LSU load 延迟
    localparam int HIST_NR_CNT    = 2 * HIST_NR_BUCKET;

    // 以后每加一块：Xxx_BASE = 上一块基址 + 上一块大小
    localparam int PERF_NR_CNT = HIST_BASE + HIST_NR_CNT;
    // npc: 2 + 14 + 24 + 31 + 16 = 87    SoC: 2 + 22 + 40 + 31 + 16 = 111

endpackage
`endif
`endif
`endif
