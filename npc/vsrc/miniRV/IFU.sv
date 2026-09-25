import defs_pkg::*;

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
    AXI4.Master                   bus
);

    enum logic [1:0] {IDLE, WAIT_RD, HOLD} current, next;

    logic fire;
    assign fire = ifu_valid && idu_ready;

    always_comb begin
        next = current;
        unique case (current)
            IDLE: begin
                if (bus.ARvalid && bus.ARready)
                    next = WAIT_RD;
            end
            WAIT_RD: begin
                // 响应一到就成交，释放共享总线；指令进寄存器
                if (bus.Rvalid && bus.Rready)
                    next = HOLD;
            end
            HOLD: begin
                if (idu_ready)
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
    // 仿真专用性能计数器：Makefile PERF=1 且由 Verilator 编译时才包含。
    // 复位后每拍恰好落入下面六类之一，六者之和等于总周期数。
    logic [63:0] ifu_ar_stall_cnt;    // IDLE    && !ARready  ：取指地址发不出去
    logic [63:0] ifu_ar_hs_cnt;       // IDLE    &&  ARready  ：取指地址握手
    logic [63:0] ifu_r_stall_cnt;     // WAIT_RD && !Rvalid   ：等存储器返回指令
    logic [63:0] ifu_fetch_cnt;       // WAIT_RD &&  Rvalid   ：取到指令
    logic [63:0] ifu_hold_stall_cnt;  // HOLD    && !idu_ready：已取到，后端还没接走
    logic [63:0] ifu_fire_cnt;        // HOLD    &&  idu_ready：指令交给后端
    // 按 PC 所在存储区域统计取指次数和取指拍数（IDLE + WAIT_RD）
    logic [63:0] ifu_fetch_region_cnt   [PERF_NR_REGION];
    logic [63:0] ifu_fetch_region_cycle [PERF_NR_REGION];

    perf_region_e ifu_region;
    assign ifu_region = perf_region(PC_current);

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            ifu_ar_stall_cnt   <= '0;
            ifu_ar_hs_cnt      <= '0;
            ifu_r_stall_cnt    <= '0;
            ifu_fetch_cnt      <= '0;
            ifu_hold_stall_cnt <= '0;
            ifu_fire_cnt       <= '0;
            for (int i = 0; i < PERF_NR_REGION; i++) begin
                ifu_fetch_region_cnt[i]   <= '0;
                ifu_fetch_region_cycle[i] <= '0;
            end
        end else begin
            case (current)
                IDLE:    if (bus.ARready) ifu_ar_hs_cnt      <= ifu_ar_hs_cnt + 1;
                         else             ifu_ar_stall_cnt   <= ifu_ar_stall_cnt + 1;
                WAIT_RD: if (bus.Rvalid)  ifu_fetch_cnt      <= ifu_fetch_cnt + 1;
                         else             ifu_r_stall_cnt    <= ifu_r_stall_cnt + 1;
                HOLD:    if (idu_ready)   ifu_fire_cnt       <= ifu_fire_cnt + 1;
                         else             ifu_hold_stall_cnt <= ifu_hold_stall_cnt + 1;
                default: ;
            endcase
            if (current != HOLD)
                ifu_fetch_region_cycle[ifu_region] <= ifu_fetch_region_cycle[ifu_region] + 1;
            if (current == WAIT_RD && bus.Rvalid)
                ifu_fetch_region_cnt[ifu_region] <= ifu_fetch_region_cnt[ifu_region] + 1;
        end
    end
`endif
`endif

endmodule
