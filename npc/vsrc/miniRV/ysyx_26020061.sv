// 对接 ysyxSoC 的 CPU 顶层（与 ysyxSoC/spec/cpu-interface.md / CPU.scala BlackBox 一致）
// 不含 SRAM/UART；含 CLINT(mtime)。请将模块名换成你的 8 位学号后同步改 CPU.scala。
import defs_pkg::*;

module ysyx_26020061 #(
    parameter DATA_WIDTH = 32,
    parameter ADDR_WIDTH = 24,
    parameter REG_COUNT  = 16,
    parameter RESET_VEC  = 32'h3000_0000
) (
    input  logic        clock,
    input  logic        reset,
    input  logic        io_interrupt,

    input  logic        io_master_awready,
    output logic        io_master_awvalid,
    output logic [31:0] io_master_awaddr,
    output logic [3:0]  io_master_awid,
    output logic [7:0]  io_master_awlen,
    output logic [2:0]  io_master_awsize,
    output logic [1:0]  io_master_awburst,
    input  logic        io_master_wready,
    output logic        io_master_wvalid,
    output logic [31:0] io_master_wdata,
    output logic [3:0]  io_master_wstrb,
    output logic        io_master_wlast,
    output logic        io_master_bready,
    input  logic        io_master_bvalid,
    input  logic [1:0]  io_master_bresp,
    input  logic [3:0]  io_master_bid,
    input  logic        io_master_arready,
    output logic        io_master_arvalid,
    output logic [31:0] io_master_araddr,
    output logic [3:0]  io_master_arid,
    output logic [7:0]  io_master_arlen,
    output logic [2:0]  io_master_arsize,
    output logic [1:0]  io_master_arburst,
    output logic        io_master_rready,
    input  logic        io_master_rvalid,
    input  logic [1:0]  io_master_rresp,
    input  logic [31:0] io_master_rdata,
    input  logic        io_master_rlast,
    input  logic [3:0]  io_master_rid,

    output logic        io_slave_awready,
    input  logic        io_slave_awvalid,
    input  logic [31:0] io_slave_awaddr,
    input  logic [3:0]  io_slave_awid,
    input  logic [7:0]  io_slave_awlen,
    input  logic [2:0]  io_slave_awsize,
    input  logic [1:0]  io_slave_awburst,
    output logic        io_slave_wready,
    input  logic        io_slave_wvalid,
    input  logic [31:0] io_slave_wdata,
    input  logic [3:0]  io_slave_wstrb,
    input  logic        io_slave_wlast,
    input  logic        io_slave_bready,
    output logic        io_slave_bvalid,
    output logic [1:0]  io_slave_bresp,
    output logic [3:0]  io_slave_bid,
    output logic        io_slave_arready,
    input  logic        io_slave_arvalid,
    input  logic [31:0] io_slave_araddr,
    input  logic [3:0]  io_slave_arid,
    input  logic [7:0]  io_slave_arlen,
    input  logic [2:0]  io_slave_arsize,
    input  logic [1:0]  io_slave_arburst,
    input  logic        io_slave_rready,
    output logic        io_slave_rvalid,
    output logic [1:0]  io_slave_rresp,
    output logic [31:0] io_slave_rdata,
    output logic        io_slave_rlast,
    output logic [3:0]  io_slave_rid
);

    // 仿真调试信号（非 SoC 顶层端口，供仿真主程经 DUT_CPU_SIG 层次引用）
    logic [DATA_WIDTH-1:0] PC_current  /* verilator public_flat_rd */;
    logic [DATA_WIDTH-1:0] PC_next     /* verilator public_flat_rd */;
    logic [DATA_WIDTH-1:0] instruction /* verilator public_flat_rd */;
    logic [DATA_WIDTH-1:0] gpr [REG_COUNT-1:0] /* verilator public_flat_rd */;
    CSR_bundle_out csr_bundle /* verilator public_flat_rd */;
    logic fire /* verilator public_flat_rd */;
    logic flush;

    logic rst_n;
    assign rst_n = ~reset;

    // 未使用的 slave：输出拉 0；输入悬空（由端口列表接收但不使用）
    assign io_slave_awready = 1'b0;
    assign io_slave_wready  = 1'b0;
    assign io_slave_bvalid  = 1'b0;
    assign io_slave_bresp   = 2'b00;
    assign io_slave_bid     = 4'b0;
    assign io_slave_arready = 1'b0;
    assign io_slave_rvalid  = 1'b0;
    assign io_slave_rresp   = 2'b00;
    assign io_slave_rdata   = 32'b0;
    assign io_slave_rlast   = 1'b0;
    assign io_slave_rid     = 4'b0;

    localparam REG_ADDR_WIDTH = $clog2(REG_COUNT);
    logic [REG_ADDR_WIDTH-1:0] Rs1_addr, Rs2_addr, Rd_addr;
    logic [DATA_WIDTH-1:0] Rs1_data, Rs2_data, Wb_data;
    logic lsu_ready;
    logic [DATA_WIDTH-1:0] alu_result;
    logic ALU_zero;
    logic [DATA_WIDTH-1:0] mem_load_data;
    logic [DATA_WIDTH-1:0] imm_ext;
    logic [DATA_WIDTH-1:0] CSR_reg;
    Ctrl_sig_t ctrl_sig;
    logic idu_ready;
    logic ifu_valid;

    AXI4 #(.XLEN(DATA_WIDTH)) lsu_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) ifu_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) cpu_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) ext_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) timer_bus (clock);

    IFU #(.DATA_WIDTH(DATA_WIDTH), .ADDR_WIDTH(ADDR_WIDTH), .RESET_VEC(RESET_VEC)) ifu (
        .clk(clock), .rst_n(rst_n),
        .idu_ready(idu_ready),
        .PC_current(PC_current), .PC_next(PC_next),
        .instruction(instruction), .ifu_valid(ifu_valid),
        .bus(ifu_bus.Master)
    );
    assign fire = ifu_valid && idu_ready;

    IDU #(.DATA_WIDTH(DATA_WIDTH), .REG_ADDR_WIDTH(REG_ADDR_WIDTH)) idu (
        .clk(clock), .rst_n(rst_n),
        .lsu_ready(lsu_ready), .inst(instruction), .ifu_valid(ifu_valid),
        .rs1_addr(Rs1_addr), .rs2_addr(Rs2_addr), .rd_addr(Rd_addr),
        .imm(imm_ext), .ctrl_sig(ctrl_sig), .idu_ready(idu_ready)
    );

    RegisterFile #(.DATA_WIDTH(DATA_WIDTH), .REG_COUNT(REG_COUNT)) regfile (
        .clk(clock), .rst_n(rst_n),
        .rs1_addr(Rs1_addr), .rs2_addr(Rs2_addr), .rd_addr(Rd_addr),
        .rs1_data(Rs1_data), .rs2_data(Rs2_data), .write_data(Wb_data),
        .reg_write_en(ctrl_sig.reg_write_en && fire),
        .gpr(gpr)
    );

    logic [DATA_WIDTH-1:0] alu_a, alu_b;
    always_comb begin
        unique case (ctrl_sig.ALU_b_src_sel)
            B_SRC_REG: alu_b = Rs2_data;
            B_SRC_IMM: alu_b = imm_ext;
            default:   alu_b = 'x;
        endcase
    end
    always_comb begin
        unique case (ctrl_sig.ALU_a_src_sel)
            A_SRC_REG: alu_a = Rs1_data;
            A_SRC_IMM: alu_a = imm_ext;
            A_SRC_PC:  alu_a = $unsigned(PC_current);
            default:   alu_a = 'x;
        endcase
    end

    EXU #(.DATA_WIDTH(DATA_WIDTH)) exu (
        .alu_a(alu_a), .alu_b(alu_b), .ALU_op(ctrl_sig.ALU_op),
        .alu_zero(ALU_zero), .ALU_result(alu_result)
    );

    CSRFile #(.XLEN(DATA_WIDTH)) csrfile (
        .clk(clock), .rst_n(rst_n),
        .ctrl_sig(ctrl_sig), .csr_instruction(instruction),
        .PC_current(PC_current), .CSR_RS1(Rs1_data), .CSR_imm(imm_ext),
        .csr_write_en(ctrl_sig.WB_sel == CSR && ctrl_sig.reg_write_en),
        .csr_read_out(CSR_reg), .csr_bundle_out(csr_bundle)
    );

    // 外部中断接入（当前仅接线，中断处理可后续扩展）
    logic unused_intr;
    assign unused_intr = io_interrupt;

    LSU #(.XLEN(DATA_WIDTH)) lsu (
        .clk(clock), .rst_n(rst_n),
        .addr(alu_result), .store_data(Rs2_data),
        .mem_size(ctrl_sig.mem_size), .mem_sign(ctrl_sig.mem_sign),
        .mem_write_en(ctrl_sig.mem_write_en), .mem_read_en(ctrl_sig.mem_read_en),
        .ifu_valid(ifu_valid), .load_data(mem_load_data), .lsu_ready(lsu_ready),
        .bus(lsu_bus.Master)
    );

    Arbiter #(.XLEN(DATA_WIDTH)) arbiter (
        .clk(clock), .rst_n(rst_n),
        .lsu(lsu_bus.Slave), .ifu(ifu_bus.Slave), .xbar(cpu_bus.Master)
    );

    ClintXbar #(.XLEN(DATA_WIDTH)) clint_xbar (
        .clk(clock), .rst_n(rst_n),
        .cpu(cpu_bus.Slave), .ext(ext_bus.Master), .clint(timer_bus.Master)
    );

    Timer #(.XLEN(DATA_WIDTH)) clint (
        .clk(clock), .rst_n(rst_n), .bus(timer_bus.Slave)
    );

    WBU #(.XLEN(DATA_WIDTH), .ADDR_WIDTH(ADDR_WIDTH)) wbu (
        .alu_result(alu_result), .mem_load_data(mem_load_data),
        .ctrl_sig(ctrl_sig), .PC_current(PC_current), .PC_rel_imm(imm_ext),
        .CSR_tvec(csr_bundle.CSR_tvec), .CSR_epc(csr_bundle.CSR_epc),
        .instruction(instruction), .CSR_data(CSR_reg),
        .WB_data(Wb_data), .PC_next(PC_next)
    );

    // ext_bus ↔ io_master_*
    assign io_master_awvalid = ext_bus.AWvalid;
    assign io_master_awaddr  = ext_bus.AWaddr;
    assign io_master_awid    = ext_bus.AWid;
    assign io_master_awlen   = ext_bus.AWlen;
    assign io_master_awsize  = ext_bus.AWsize;
    assign io_master_awburst = ext_bus.AWburst;
    assign ext_bus.AWready   = io_master_awready;

    assign io_master_wvalid = ext_bus.Wvalid;
    assign io_master_wdata  = ext_bus.Wdata;
    assign io_master_wstrb  = ext_bus.Wstrb;
    assign io_master_wlast  = ext_bus.Wlast;
    assign ext_bus.Wready   = io_master_wready;

    assign io_master_bready = ext_bus.Bready;
    assign ext_bus.Bvalid   = io_master_bvalid;
    assign ext_bus.Bresp    = io_master_bresp;
    assign ext_bus.Bid      = io_master_bid;

    assign io_master_arvalid = ext_bus.ARvalid;
    assign io_master_araddr  = ext_bus.ARaddr;
    assign io_master_arid    = ext_bus.ARid;
    assign io_master_arlen   = ext_bus.ARlen;
    assign io_master_arsize  = ext_bus.ARsize;
    assign io_master_arburst = ext_bus.ARburst;
    assign ext_bus.ARready   = io_master_arready;

    assign io_master_rready = ext_bus.Rready;
    assign ext_bus.Rvalid   = io_master_rvalid;
    assign ext_bus.Rresp    = io_master_rresp;
    assign ext_bus.Rdata    = io_master_rdata;
    assign ext_bus.Rlast    = io_master_rlast;
    assign ext_bus.Rid      = io_master_rid;

// `ifdef 只能跟一个宏名，不能写 &&；两个条件都要成立就嵌套
`ifdef PERF
`ifdef VERILATOR
    // ======================= 仿真专用性能计数器 =======================
    // PERF 由仿真 Makefile（PERF=1）定义，VERILATOR 只在 Verilator 下存在，
    // 这一段连同 IFU/LSU 里的计数器都不会进网表。
    // 报告在 final 块里输出，由仿真环境在结束时调用 top->final() 触发。
    typedef enum logic [3:0] {
        IC_ALU_R, IC_ALU_I, IC_UPPER, IC_LOAD, IC_STORE, IC_BRANCH,
        IC_JAL, IC_JALR, IC_CSR, IC_SYSTEM, IC_OTHER
    } inst_class_e;
    localparam int NR_INST_CLASS = 11;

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

    logic [63:0] perf_cycle_cnt;
    logic [63:0] perf_gap;                  // 距上一次 fire 已经过去的拍数
    logic [63:0] perf_class_cnt   [NR_INST_CLASS];
    logic [63:0] perf_class_cycle [NR_INST_CLASS];
    logic [63:0] perf_exu_done_cnt;         // 结果来自 ALU 的指令提交
    logic [63:0] perf_branch_taken_cnt;
    // 仲裁器在 IDLE 拍不给任何主机 ready，这部分等待单独拎出来
    logic [63:0] perf_ifu_arb_wait_cnt;
    logic [63:0] perf_lsu_rd_arb_wait_cnt;
    logic [63:0] perf_lsu_wr_arb_wait_cnt;

    inst_class_e perf_class;
    logic        perf_uses_alu;
    assign perf_class    = inst_class(instruction);
    assign perf_uses_alu = perf_class inside {IC_ALU_R, IC_ALU_I, IC_UPPER, IC_LOAD,
                                              IC_STORE, IC_BRANCH, IC_JALR};

    always_ff @(posedge clock or negedge rst_n) begin
        if (!rst_n) begin
            perf_cycle_cnt           <= '0;
            perf_gap                 <= '0;
            perf_exu_done_cnt        <= '0;
            perf_branch_taken_cnt    <= '0;
            perf_ifu_arb_wait_cnt    <= '0;
            perf_lsu_rd_arb_wait_cnt <= '0;
            perf_lsu_wr_arb_wait_cnt <= '0;
            for (int i = 0; i < NR_INST_CLASS; i++) begin
                perf_class_cnt[i]   <= '0;
                perf_class_cycle[i] <= '0;
            end
        end else begin
            perf_cycle_cnt <= perf_cycle_cnt + 1;
            if (fire) begin
                perf_class_cnt[perf_class]   <= perf_class_cnt[perf_class] + 1;
                perf_class_cycle[perf_class] <= perf_class_cycle[perf_class] + perf_gap + 1;
                perf_gap <= '0;
                if (perf_uses_alu)
                    perf_exu_done_cnt <= perf_exu_done_cnt + 1;
                if (perf_class == IC_BRANCH && PC_next != PC_current + 32'd4)
                    perf_branch_taken_cnt <= perf_branch_taken_cnt + 1;
            end else begin
                perf_gap <= perf_gap + 1;
            end
            if (ifu_bus.ARvalid && !cpu_bus.ARvalid)
                perf_ifu_arb_wait_cnt <= perf_ifu_arb_wait_cnt + 1;
            if (lsu_bus.ARvalid && !cpu_bus.ARvalid)
                perf_lsu_rd_arb_wait_cnt <= perf_lsu_rd_arb_wait_cnt + 1;
            if ((lsu_bus.AWvalid && !cpu_bus.AWvalid) || (lsu_bus.Wvalid && !cpu_bus.Wvalid))
                perf_lsu_wr_arb_wait_cnt <= perf_lsu_wr_arb_wait_cnt + 1;
        end
    end

    function automatic real perf_div(input logic [63:0] a, input logic [63:0] b);
        return (b == 0) ? 0.0 : real'(a) / real'(b);
    endfunction

    function automatic void perf_check(input string what, input logic [63:0] lhs,
                                       input logic [63:0] rhs);
        $display("  [%s] %s : %0d == %0d", (lhs == rhs) ? "PASS" : "FAIL", what, lhs, rhs);
    endfunction

    final begin
        logic [63:0] insts, cycles, no_fire, fetch_cycles, sum_cnt, sum_cycle, alu_cnt;
        logic [63:0] rgn_sum, lsu_rd_down_wait, ifu_ar_down_wait;
        inst_class_e  c;
        perf_region_e r;

        insts        = ifu.ifu_fire_cnt;
        cycles       = perf_cycle_cnt;
        no_fire      = cycles - insts;
        fetch_cycles = ifu.ifu_ar_stall_cnt + ifu.ifu_ar_hs_cnt
                     + ifu.ifu_r_stall_cnt + ifu.ifu_fetch_cnt;
        ifu_ar_down_wait = ifu.ifu_ar_stall_cnt - perf_ifu_arb_wait_cnt;
        lsu_rd_down_wait = lsu.lsu_ar_stall_cnt - perf_lsu_rd_arb_wait_cnt;

        $display("");
        $display("==================== NPC performance counters ====================");
        $display("cycles %0d  insts %0d  IPC %.4f  CPI %.2f",
                 cycles, insts, perf_div(insts, cycles), perf_div(cycles, insts));

        $display("---- instruction mix (cycles = fire-to-fire interval) ----");
        $display("  %10s %10s %8s %12s %10s", "class", "count", "ratio", "cycles", "avg_cyc");
        sum_cnt = '0; sum_cycle = '0;
        for (int i = 0; i < NR_INST_CLASS; i++) begin
            c = inst_class_e'(i);
            sum_cnt   = sum_cnt   + perf_class_cnt[i];
            sum_cycle = sum_cycle + perf_class_cycle[i];
            $display("  %10s %10d %7.2f%% %12d %10.2f", c.name(), perf_class_cnt[i],
                     100.0 * perf_div(perf_class_cnt[i], insts), perf_class_cycle[i],
                     perf_div(perf_class_cycle[i], perf_class_cnt[i]));
        end
        $display("  branch taken %0d / %0d (%.2f%%)", perf_branch_taken_cnt,
                 perf_class_cnt[IC_BRANCH],
                 100.0 * perf_div(perf_branch_taken_cnt, perf_class_cnt[IC_BRANCH]));
        $display("  EXU done %0d", perf_exu_done_cnt);

        $display("---- IFU: why no instruction is delivered (%% of %0d non-fire cycles) ----",
                 no_fire);
        $display("  %-34s %12d %7.2f%%", "AR wait: arbiter not granted", perf_ifu_arb_wait_cnt,
                 100.0 * perf_div(perf_ifu_arb_wait_cnt, no_fire));
        $display("  %-34s %12d %7.2f%%", "AR wait: downstream not ready", ifu_ar_down_wait,
                 100.0 * perf_div(ifu_ar_down_wait, no_fire));
        $display("  %-34s %12d %7.2f%%", "AR handshake", ifu.ifu_ar_hs_cnt,
                 100.0 * perf_div(ifu.ifu_ar_hs_cnt, no_fire));
        $display("  %-34s %12d %7.2f%%", "R wait: memory latency", ifu.ifu_r_stall_cnt,
                 100.0 * perf_div(ifu.ifu_r_stall_cnt, no_fire));
        $display("  %-34s %12d %7.2f%%", "R return: inst latched", ifu.ifu_fetch_cnt,
                 100.0 * perf_div(ifu.ifu_fetch_cnt, no_fire));
        $display("  %-34s %12d %7.2f%%", "HOLD: backend (LSU) busy", ifu.ifu_hold_stall_cnt,
                 100.0 * perf_div(ifu.ifu_hold_stall_cnt, no_fire));
        $display("  fetches %0d  avg fetch latency %.2f cycles",
                 ifu.ifu_fetch_cnt, perf_div(fetch_cycles, ifu.ifu_fetch_cnt));
        for (int i = 0; i < PERF_NR_REGION; i++) begin
            r = perf_region_e'(i);
            if (ifu.ifu_fetch_region_cycle[i] != 0)
                $display("    %-9s fetches %10d  avg latency %8.2f", r.name(),
                         ifu.ifu_fetch_region_cnt[i],
                         perf_div(ifu.ifu_fetch_region_cycle[i], ifu.ifu_fetch_region_cnt[i]));
        end

        $display("---- LSU ----");
        $display("  loads  %0d  avg latency %.2f cycles", lsu.lsu_load_cnt,
                 perf_div(lsu.lsu_load_cycle_cnt, lsu.lsu_load_cnt));
        $display("    per load: arbiter %.2f + AR wait %.2f + AR hs 1 + R wait %.2f + R return 1",
                 perf_div(perf_lsu_rd_arb_wait_cnt, lsu.lsu_load_cnt),
                 perf_div(lsu_rd_down_wait, lsu.lsu_load_cnt),
                 perf_div(lsu.lsu_r_stall_cnt, lsu.lsu_load_cnt));
        $display("  stores %0d  avg latency %.2f cycles", lsu.lsu_store_cnt,
                 perf_div(lsu.lsu_store_cycle_cnt, lsu.lsu_store_cnt));
        $display("    per store: AW/W phase %.2f (arbiter %.2f) + B wait %.2f + B return 1",
                 perf_div(lsu.lsu_aw_w_cycle_cnt, lsu.lsu_store_cnt),
                 perf_div(perf_lsu_wr_arb_wait_cnt, lsu.lsu_store_cnt),
                 perf_div(lsu.lsu_b_stall_cnt, lsu.lsu_store_cnt));
        for (int i = 0; i < PERF_NR_REGION; i++) begin
            r = perf_region_e'(i);
            if (lsu.lsu_load_region_cnt[i] != 0 || lsu.lsu_store_region_cnt[i] != 0)
                $display("    %-9s loads %10d (avg %7.2f)  stores %10d (avg %7.2f)", r.name(),
                         lsu.lsu_load_region_cnt[i],
                         perf_div(lsu.lsu_load_region_cycle[i], lsu.lsu_load_region_cnt[i]),
                         lsu.lsu_store_region_cnt[i],
                         perf_div(lsu.lsu_store_region_cycle[i], lsu.lsu_store_region_cnt[i]));
        end

        $display("---- consistency checks ----");
        alu_cnt = perf_class_cnt[IC_ALU_R] + perf_class_cnt[IC_ALU_I] + perf_class_cnt[IC_UPPER]
                + perf_class_cnt[IC_LOAD]  + perf_class_cnt[IC_STORE] + perf_class_cnt[IC_BRANCH]
                + perf_class_cnt[IC_JALR];
        rgn_sum = '0;
        for (int i = 0; i < PERF_NR_REGION; i++)
            rgn_sum = rgn_sum + ifu.ifu_fetch_region_cycle[i];
        perf_check("sum(class) == IFU fire", sum_cnt, insts);
        perf_check("IFU fetch == fire + inst in HOLD", ifu.ifu_fetch_cnt,
                   insts + 64'(ifu_valid));
        perf_check("IFU AR hs == fetch + fetch in flight", ifu.ifu_ar_hs_cnt,
                   ifu.ifu_fetch_cnt + 64'(ifu_bus.Rready));
        perf_check("IFU 6-way breakdown == cycles", fetch_cycles + ifu.ifu_hold_stall_cnt
                   + insts, cycles);
        perf_check("IFU region cycles == fetch cycles", rgn_sum, fetch_cycles);
        perf_check("class LOAD == LSU loads", perf_class_cnt[IC_LOAD], lsu.lsu_load_cnt);
        perf_check("class STORE == LSU stores", perf_class_cnt[IC_STORE], lsu.lsu_store_cnt);
        perf_check("EXU done == ALU-using classes", perf_exu_done_cnt, alu_cnt);
        perf_check("load cycles == AR wait + R wait + 2*loads", lsu.lsu_load_cycle_cnt,
                   lsu.lsu_ar_stall_cnt + lsu.lsu_r_stall_cnt + 2 * lsu.lsu_load_cnt);
        perf_check("store cycles == AW/W + B wait + stores", lsu.lsu_store_cycle_cnt,
                   lsu.lsu_aw_w_cycle_cnt + lsu.lsu_b_stall_cnt + lsu.lsu_store_cnt);
        perf_check("IFU HOLD stall == LSU busy cycles", ifu.ifu_hold_stall_cnt,
                   (lsu.lsu_load_cycle_cnt - lsu.lsu_load_cnt)
                   + (lsu.lsu_store_cycle_cnt - lsu.lsu_store_cnt));
        perf_check("sum(class cycles) + tail == cycles", sum_cycle + perf_gap, cycles);
        $display("===================================================================");
    end
`endif
`endif

endmodule
