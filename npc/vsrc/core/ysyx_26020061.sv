// 对接 ysyxSoC 的 CPU 顶层（与 ysyxSoC/spec/cpu-interface.md / CPU.scala BlackBox 一致）
// 不含 SRAM/UART；含 CLINT(mtime)。请将模块名换成你的 8 位学号后同步改 CPU.scala。
import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;   // 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在
`endif
`endif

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

    // IFU ↔ Icache 握手
    logic        icache_req_valid;
    logic        icache_req_ready;
    logic [31:0] icache_req_addr;
    logic        icache_resp_valid;
    logic        icache_resp_ready;
    logic [31:0] icache_resp_inst;

    logic rst_n /* verilator public_flat_rd */;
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
    AXI4 #(.XLEN(DATA_WIDTH)) inst_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) cpu_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) ext_bus   (clock);
    AXI4 #(.XLEN(DATA_WIDTH)) timer_bus (clock);

`ifdef PERF
`ifdef VERILATOR
    // 各模块自己的计数器块（端口只出数值，不出名字/格式）
    logic [63:0] ifu_perf [IFU_NR_CNT];
    logic [63:0] lsu_perf [LSU_NR_CNT];
    logic [63:0] ic_perf  [IC_NR_CNT];
    logic [63:0] ifu_hist [HIST_NR_BUCKET];
    logic [63:0] lsu_hist [HIST_NR_BUCKET];
    logic [63:0] ic_hist  [HIST_NR_BUCKET];
`endif
`endif

    IFU #(.DATA_WIDTH(DATA_WIDTH), .ADDR_WIDTH(ADDR_WIDTH), .RESET_VEC(RESET_VEC)) ifu (
        .clk(clock), .rst_n(rst_n),
        .PC_next(PC_next), .idu_ready(idu_ready),
        .icache_req_valid(icache_req_valid),
        .icache_req_ready(icache_req_ready),
        .icache_req_addr(icache_req_addr),
        .icache_resp_valid(icache_resp_valid),
        .icache_resp_inst(icache_resp_inst),
        .ifu_valid(ifu_valid),
        .ifu_ready(icache_resp_ready),
        .PC_current(PC_current),

`ifdef PERF
`ifdef VERILATOR
        .perf_blk(ifu_perf),
        .perf_hist(ifu_hist),
`endif
`endif
        .instruction(instruction)
    );

    assign fire = ifu_valid && idu_ready;

    Icache #(.SIZE(4), .LINES(64), .XLEN(DATA_WIDTH)) icache (
        .clk(clock), .rst_n(rst_n),
        .addr_valid(icache_req_valid),
        .addr(icache_req_addr),
        .cache_ready(icache_req_ready),
        .inst_ready(icache_resp_ready),
        .inst_valid(icache_resp_valid),
        .inst(icache_resp_inst),
`ifdef PERF
`ifdef VERILATOR
        .perf_blk(ic_perf),
        .perf_hist(ic_hist),
`endif
`endif
        .bus(inst_bus.Master)
    );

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
        .reg_write_en(ctrl_sig.reg_write_en && fire)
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
`ifdef PERF
`ifdef VERILATOR
        .perf_blk(lsu_perf),
        .perf_hist(lsu_hist),
`endif
`endif
        .bus(lsu_bus.Master)
    );

    Arbiter #(.XLEN(DATA_WIDTH)) arbiter (
        .clk(clock), .rst_n(rst_n),
        .lsu(lsu_bus.Slave), .ifu(inst_bus.Slave), .core(cpu_bus.Master)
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

`ifdef PERF
`ifdef VERILATOR
    // ======================= 性能计数器（采集）=======================
    // perf_flat 是"扁平数值 ABI"：RTL 只保证索引顺序，名字/单位/格式/校验全在 C++
    logic [63:0] top_perf [TOP_NR_CNT];
    logic [63:0] perf_flat [PERF_NR_CNT] /* verilator public_flat_rd */;

    always_comb begin
        perf_flat[HDR_ABI] = 64'(PERF_ABI_VERSION);
        perf_flat[HDR_NR ] = 64'(PERF_NR_CNT);
        for (int i = 0; i < IFU_NR_CNT; i++) perf_flat[IFU_BASE + i] = ifu_perf[i];
        for (int i = 0; i < LSU_NR_CNT; i++) perf_flat[LSU_BASE + i] = lsu_perf[i];
        for (int i = 0; i < TOP_NR_CNT; i++) perf_flat[TOP_BASE + i] = top_perf[i];
        for (int i = 0; i < HIST_NR_BUCKET; i++) perf_flat[HIST_IFU_FETCH + i] = ifu_hist[i];
        for (int i = 0; i < HIST_NR_BUCKET; i++) perf_flat[HIST_LSU_LOAD  + i] = lsu_hist[i];
        for (int i = 0; i < IC_HIST_AXI; i++) perf_flat[IC_BASE + i] = ic_perf[i];   // 标量段
        for (int i = 0; i < HIST_NR_BUCKET; i++) perf_flat[IC_BASE + IC_HIST_AXI + i] = ic_hist[i];
        perf_flat[IC_BASE + IC_MISS_STALL_CYC] = ic_perf[IC_MISS_STALL_CYC];         // TMT（追加在桶之后）
    end

    // ---- TOP 块（提交级）：fire = 提交沿前一拍为高 ----
    inst_class_e perf_class;
    logic        perf_uses_alu;
    assign perf_class    = inst_class(instruction);
    assign perf_uses_alu = perf_class inside {ALU_R, ALU_I, UPPER, LOAD,
                                              STORE, BRANCH, JALR};

    perf_ctr u_cyc        (.clk(clock), .rst_n(rst_n), .inc(1'b1),
                           .val(top_perf[TOP_CYCLE]));
    perf_ctr u_exu_done   (.clk(clock), .rst_n(rst_n), .inc(fire && perf_uses_alu),
                           .val(top_perf[TOP_EXU_DONE]));
    perf_ctr u_branch_tkn (.clk(clock), .rst_n(rst_n),
                           .inc(fire && perf_class == BRANCH && PC_next != PC_current + 32'd4),
                           .val(top_perf[TOP_BRANCH_TAKEN]));
    // 仲裁器是"LSU 优先"：Icache 的 miss AR 被 LSU 抢走时这里计数（原来判 `!cpu_bus.ARvalid` 恒为 0）
    perf_ctr u_ic_arb_wait(.clk(clock), .rst_n(rst_n),
                           .inc(inst_bus.ARvalid && lsu_bus.ARvalid),
                           .val(top_perf[TOP_IC_ARB_WAIT]));
    perf_ctr u_lsu_rd_wait (.clk(clock), .rst_n(rst_n), .inc(lsu_bus.ARvalid && !cpu_bus.ARvalid),
                            .val(top_perf[TOP_LSU_RD_ARB_WAIT]));
    perf_ctr u_lsu_wr_wait (.clk(clock), .rst_n(rst_n),
                            .inc((lsu_bus.AWvalid && !cpu_bus.AWvalid) ||
                                 (lsu_bus.Wvalid  && !cpu_bus.Wvalid)),
                            .val(top_perf[TOP_LSU_WR_ARB_WAIT]));
    for (genvar c = 0; c < PERF_NR_ICLASS; c++) begin : g_cls
        // int'() 抹掉 4 bit 枚举与 32 bit 循环变量的位宽差异，避免 WIDTHEXPAND
        perf_ctr u_cls_cnt (.clk(clock), .rst_n(rst_n), .inc(fire && int'(perf_class) == c),
                            .val(top_perf[TOP_CLASS_CNT + c]));
    end

    // gap / class_cycle 是累加器（fire 拍清零、或累加"距上次 fire 的拍数"），不是一拍一加的计数器
    always_ff @(posedge clock or negedge rst_n) begin
        if (!rst_n) begin
            top_perf[TOP_GAP] <= '0;
            for (int i = 0; i < PERF_NR_ICLASS; i++) top_perf[TOP_CLASS_CYC + i] <= '0;
        end else if (fire) begin
            for (int i = 0; i < PERF_NR_ICLASS; i++)
                if (int'(perf_class) == i)
                    top_perf[TOP_CLASS_CYC + i] <= top_perf[TOP_CLASS_CYC + i]
                                                 + top_perf[TOP_GAP] + 1'b1;
            top_perf[TOP_GAP] <= '0;
        end else begin
            top_perf[TOP_GAP] <= top_perf[TOP_GAP] + 1'b1;
        end
    end

    // 报告时刻的活信号（两条校验要用，见 perf_pkg.sv 的 *_LIVE_* 索引）
    // INFLIGHT = IFU 在 WAIT_RD：三态互斥，`!ifu_valid` 排除 HOLD，`icache_resp_ready`(=ifu_ready) 只在 WAIT_RD 为高
    assign top_perf[TOP_LIVE_IFU_VALID]    = 64'(ifu_valid);
    assign top_perf[TOP_LIVE_IFU_INFLIGHT] = 64'(!ifu_valid && icache_resp_ready);
`endif
`endif

endmodule
