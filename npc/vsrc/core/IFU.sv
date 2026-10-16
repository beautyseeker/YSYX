import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;   // 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在
`endif
`endif

module IFU #(parameter DATA_WIDTH = 32, ADDR_WIDTH = 18, RESET_VEC = 32'h8000_0000)
(
    input logic                  clk,
    input logic                  rst_n,
    input logic [DATA_WIDTH-1:0] PC_next,
    input logic                  idu_ready,
    // input logic                  i_flush,

    output logic [DATA_WIDTH-1:0] PC_current,
    output logic [DATA_WIDTH-1:0] instruction,
    output logic                  ifu_valid,
`ifdef PERF
`ifdef VERILATOR
    // 本模块自己的计数器块（只暴露数值，不含任何格式/名字）；索引见 perf_pkg.sv
    output logic [63:0]           perf_blk [IFU_NR_CNT],
    // 延迟直方图（P2.2）：独立小数组，桶号是模块本地 0..HIST_NR_BUCKET-1
    output logic [63:0]           perf_hist [HIST_NR_BUCKET],
`endif
`endif
    AXI4.Master                   bus
);

    enum logic [1:0] {IDLE, WAIT_RD, HOLD} current, next;

    logic fire;
    assign fire = ifu_valid && idu_ready;

    always_comb begin
        next = current;
        unique case (current)
            IDLE: begin
                if (bus.ARvalid && bus.ARready)  // 发起取指请求
                    next = WAIT_RD;
            end
            WAIT_RD: begin
                if (bus.Rvalid && bus.Rready)  // 取指响应到达，锁存指令
                    next = HOLD;
            end
            HOLD: begin
                if (idu_ready)  // 指令被下游消化，释放总线
                    next = IDLE;
            end
            default: next = IDLE;
        endcase
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) current <= IDLE;
        else        current <= next;
    end

    always_ff @(posedge clk) begin
        if (current == WAIT_RD && bus.Rvalid && bus.Rready)
            instruction <= bus.Rdata;
    end

    // 单拍取指：len=0, size=word, burst=INCR
    assign bus.ARaddr  = PC_current;
    assign bus.ARvalid = current == IDLE;
    assign bus.ARid    = '0;
    assign bus.ARlen   = '0;
    assign bus.ARsize  = 3'b010;
    assign bus.ARburst = 2'b01;
    assign bus.Rready  = current == WAIT_RD;

    // IFU取指模块只读不涉及任何写通道信号
    assign bus.AWaddr  = '0;
    assign bus.AWvalid = 1'b0;
    assign bus.AWid    = '0;
    assign bus.AWlen   = '0;
    assign bus.AWsize  = '0;
    assign bus.AWburst = '0;
    assign bus.Wdata   = '0;
    assign bus.Wstrb   = '0;
    assign bus.Wvalid  = 1'b0;
    assign bus.Wlast   = 1'b0;
    assign bus.Bready  = 1'b1;

    // 只用寄存器态对外 valid，避免 respValid→译码→地址→Xbar 组合环
    assign ifu_valid   = (current == HOLD);

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            PC_current <= RESET_VEC;
        else if (fire)
            PC_current <= PC_next;
    end

`ifdef PERF
`ifdef VERILATOR
    // 取指六态（复位后每拍恰好落入其中一类）+ 按 PC 区域统计取指次数/拍数。
    // 语义与重构前逐拍等价（六态之和 == 总周期，见 docs/Perf_design.md §6.3 的恒等式）。
    perf_region_e ifu_region;
    assign ifu_region = perf_region(PC_current);

    perf_ctr u_ar_stall  (.clk, .rst_n, .inc(current == IDLE    && !bus.ARready), .val(perf_blk[IFU_AR_STALL]));
    perf_ctr u_ar_hs     (.clk, .rst_n, .inc(current == IDLE    &&  bus.ARready), .val(perf_blk[IFU_AR_HS]));
    perf_ctr u_r_stall   (.clk, .rst_n, .inc(current == WAIT_RD && !bus.Rvalid),  .val(perf_blk[IFU_R_STALL]));
    perf_ctr u_fetch     (.clk, .rst_n, .inc(current == WAIT_RD &&  bus.Rvalid),  .val(perf_blk[IFU_FETCH]));
    perf_ctr u_hold_stall(.clk, .rst_n, .inc(current == HOLD    && !idu_ready),   .val(perf_blk[IFU_HOLD_STALL]));
    perf_ctr u_fire      (.clk, .rst_n, .inc(current == HOLD    &&  idu_ready),   .val(perf_blk[IFU_FIRE]));

    for (genvar i = 0; i < PERF_NR_REGION; i++) begin : g_rgn
        perf_ctr u_rgn_cnt (.clk, .rst_n, .inc(current == WAIT_RD && bus.Rvalid && ifu_region == i),
                            .val(perf_blk[IFU_RGN_CNT + i]));
        perf_ctr u_rgn_cyc (.clk, .rst_n, .inc(current != HOLD && ifu_region == i),
                            .val(perf_blk[IFU_RGN_CYC + i]));
    end

    // 取指延迟直方图（P2.2）：AR 握手起算、R 回来那拍取值；桶 b = b+1 拍，末桶 = ">=8"。
    // 与 IFU_FETCH 同拍完成 → Σ桶 == IFU_FETCH（校验 13）。
    logic [3:0] fetch_lat;
    logic [2:0] fetch_lat_bucket;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)                                             fetch_lat <= 4'd0;
        else if (current == IDLE && bus.ARvalid && bus.ARready) fetch_lat <= 4'd1;
        else if (current == WAIT_RD && !bus.Rvalid)             fetch_lat <= fetch_lat + 4'd1;
    end
    assign fetch_lat_bucket = (fetch_lat >= 4'd8) ? 3'd7 : (fetch_lat[2:0] - 3'd1);

    for (genvar i = 0; i < HIST_NR_BUCKET; i++) begin : g_lat
        perf_ctr u_lat (.clk, .rst_n,
                        .inc(current == WAIT_RD && bus.Rvalid && fetch_lat_bucket == 3'(i)),
                        .val(perf_hist[i]));
    end
`endif
`endif
endmodule
