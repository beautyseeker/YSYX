import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;   // 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在
`endif
`endif

module IFU #(parameter DATA_WIDTH = 32, ADDR_WIDTH = 18, RESET_VEC = 32'h8000_0000)
(
    input  logic                  clk,
    input  logic                  rst_n,
    input  logic [DATA_WIDTH-1:0] PC_next,
    input  logic                  idu_ready,

    // 与 Icache 的接口
    output logic                  icache_req_valid,
    input  logic                  icache_req_ready,
    output logic [DATA_WIDTH-1:0] icache_req_addr,
    input  logic                  icache_resp_valid,

    input  logic [DATA_WIDTH-1:0] icache_resp_inst,

    output logic                  ifu_valid,
    output logic                  ifu_ready,
    output logic [DATA_WIDTH-1:0] PC_current,
`ifdef PERF
`ifdef VERILATOR
    // 本模块自己的计数器块（只暴露数值，不含任何格式/名字）；索引见 perf_pkg.sv
    output logic [63:0]           perf_blk [IFU_NR_CNT],
    // 延迟直方图（P2.2）：独立小数组，桶号是模块本地 0..HIST_NR_BUCKET-1
    output logic [63:0]           perf_hist [HIST_NR_BUCKET],
`endif
`endif
    output logic [DATA_WIDTH-1:0] instruction
);

    enum logic [1:0] {IDLE, WAIT_RD, HOLD} current, next;

    logic fire;
    assign fire = ifu_valid && idu_ready;

    always_comb begin
        next = current;
        unique case (current)
            IDLE: begin
                if (icache_req_ready)  // Icache就绪，向Icache发起取指请求
                    next = WAIT_RD;
            end
            WAIT_RD: begin
                if (icache_resp_valid)  // Icache取指合法，响应到达锁存指令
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
        if (!rst_n) begin
            current <= IDLE;
            PC_current <= RESET_VEC;
        end
        else begin
            current <= next;
            if (fire)
                PC_current <= PC_next;
            if(current == WAIT_RD && icache_resp_valid)
                instruction <= icache_resp_inst;
        end
    end

    // 只用寄存器态对外 valid，避免 respValid→译码→地址→Xbar 组合环
    assign icache_req_valid = (current == IDLE) && icache_req_ready;
    assign ifu_valid   = (current == HOLD);
    assign ifu_ready   = (current == WAIT_RD);   // WAIT_RD 才收响应；给 IDLE 会让 Icache 在 RESP 空等 2 拍
    assign icache_req_addr = PC_current;

`ifdef PERF
`ifdef VERILATOR
    // 取指六态（复位后每拍恰好落入其中一类）：等 Icache 收请求 / 等 Icache 回数据 / 等 IDU 收走。
    // 六态之和 == 总周期（docs/Perf_design.md §6.3 恒等式 4）。
    perf_region_e ifu_region;
    assign ifu_region = perf_region(PC_current);

    perf_ctr u_req_stall (.clk, .rst_n, .inc(current == IDLE    && !icache_req_ready),
                          .val(perf_blk[IFU_REQ_STALL]));
    perf_ctr u_req_hs    (.clk, .rst_n, .inc(current == IDLE    &&  icache_req_ready),
                          .val(perf_blk[IFU_REQ_HS]));
    perf_ctr u_resp_stall(.clk, .rst_n, .inc(current == WAIT_RD && !icache_resp_valid),
                          .val(perf_blk[IFU_RESP_STALL]));
    perf_ctr u_fetch     (.clk, .rst_n, .inc(current == WAIT_RD &&  icache_resp_valid),
                          .val(perf_blk[IFU_FETCH]));
    perf_ctr u_hold_stall(.clk, .rst_n, .inc(current == HOLD    && !idu_ready),
                          .val(perf_blk[IFU_HOLD_STALL]));
    perf_ctr u_fire      (.clk, .rst_n, .inc(current == HOLD    &&  idu_ready),
                          .val(perf_blk[IFU_FIRE]));

    for (genvar i = 0; i < PERF_NR_REGION; i++) begin : g_rgn
        perf_ctr u_rgn_cnt (.clk, .rst_n, .inc(current == WAIT_RD && icache_resp_valid && ifu_region == i),
                            .val(perf_blk[IFU_RGN_CNT + i]));
        perf_ctr u_rgn_cyc (.clk, .rst_n, .inc(current != HOLD && ifu_region == i),
                            .val(perf_blk[IFU_RGN_CYC + i]));
    end

    // 取指延迟直方图（P2.2）：请求握手起算、响应握手那拍取值；桶 b = b+1 拍，末桶 = ">=8"。
    // 与 IFU_FETCH 同拍完成 → Σ桶 == IFU_FETCH（校验 13）。
    logic [3:0] fetch_lat;
    logic [2:0] fetch_lat_bucket;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)                                        fetch_lat <= 4'd0;
        else if (current == IDLE && icache_req_ready)      fetch_lat <= 4'd1;
        else if (current == WAIT_RD && !icache_resp_valid) fetch_lat <= fetch_lat + 4'd1;
    end
    assign fetch_lat_bucket = (fetch_lat >= 4'd8) ? 3'd7 : (fetch_lat[2:0] - 3'd1);

    for (genvar i = 0; i < HIST_NR_BUCKET; i++) begin : g_lat
        perf_ctr u_lat (.clk, .rst_n,
                        .inc(current == WAIT_RD && icache_resp_valid && fetch_lat_bucket == 3'(i)),
                        .val(perf_hist[i]));
    end
`endif
`endif
endmodule
