module Xbar #(parameter XLEN = 32) (
    input  logic clk,
    input  logic rst_n,

    // 上游：来自 CPU Core Arbiter
    AXI4.Slave  core,

    // 下游：各种外设
    AXI4.Master mem,
    AXI4.Master uart,
    AXI4.Master timer
);

    // ==========================================
    // 1. 读地址路由 (AR)
    // ==========================================
    wire sel_mem   = (core.ARaddr[31:28] == 4'h8);
    wire sel_uart  = (core.ARaddr[31:12] == 20'h10000);
    wire sel_timer = (core.ARaddr[31:12] == 20'h02000);

    // 路由到 MEM
    assign mem.ARvalid   = core.ARvalid && sel_mem;
    assign mem.ARaddr    = core.ARaddr;
    assign mem.ARid      = core.ARid;
    assign mem.ARlen     = core.ARlen;
    assign mem.ARsize    = core.ARsize;
    assign mem.ARburst   = core.ARburst;

    // 路由到 UART
    assign uart.ARvalid  = core.ARvalid && sel_uart;
    assign uart.ARaddr   = core.ARaddr;
    assign uart.ARid     = core.ARid;
    assign uart.ARlen    = core.ARlen;
    assign uart.ARsize   = core.ARsize;
    assign uart.ARburst  = core.ARburst;

    // 路由到 TIMER
    assign timer.ARvalid = core.ARvalid && sel_timer;
    assign timer.ARaddr  = core.ARaddr;
    assign timer.ARid    = core.ARid;
    assign timer.ARlen   = core.ARlen;
    assign timer.ARsize  = core.ARsize;
    assign timer.ARburst = core.ARburst;

    // AR 握手
    assign core.ARready  = sel_mem   ? mem.ARready   :
                           sel_uart  ? uart.ARready  :
                           sel_timer ? timer.ARready : 1'b0;

    // ==========================================
    // 2. 读数据返回 (R)
    // ==========================================
    assign core.Rvalid = mem.Rvalid | uart.Rvalid | timer.Rvalid;
    assign core.Rdata  = mem.Rvalid ? mem.Rdata : (uart.Rvalid ? uart.Rdata : timer.Rdata);
    assign core.Rid    = mem.Rvalid ? mem.Rid   : (uart.Rvalid ? uart.Rid   : timer.Rid);
    assign core.Rlast  = mem.Rvalid ? mem.Rlast : (uart.Rvalid ? uart.Rlast : timer.Rlast);
    assign core.Rresp  = mem.Rvalid ? mem.Rresp : (uart.Rvalid ? uart.Rresp : timer.Rresp);

    assign mem.Rready   = core.Rready && mem.Rvalid;
    assign uart.Rready  = core.Rready && uart.Rvalid;
    assign timer.Rready = core.Rready && timer.Rvalid;

    // ==========================================
    // 3. 写通道路由 (AW + W)
    // ==========================================
    wire sel_aw_mem   = (core.AWaddr[31:28] == 4'h8);
    wire sel_aw_uart  = (core.AWaddr[31:12] == 20'h10000);
    wire sel_aw_timer = (core.AWaddr[31:12] == 20'h02000);

    // 路由 AW 到 MEM
    assign mem.AWvalid   = core.AWvalid && sel_aw_mem;
    assign mem.AWaddr    = core.AWaddr;
    assign mem.AWid      = core.AWid;
    assign mem.AWlen     = core.AWlen;
    assign mem.AWsize    = core.AWsize;
    assign mem.AWburst   = core.AWburst;

    // 路由 AW 到 UART
    assign uart.AWvalid  = core.AWvalid && sel_aw_uart;
    assign uart.AWaddr   = core.AWaddr;
    assign uart.AWid     = core.AWid;
    assign uart.AWlen    = core.AWlen;
    assign uart.AWsize   = core.AWsize;
    assign uart.AWburst  = core.AWburst;

    // 路由 AW 到 TIMER
    assign timer.AWvalid = core.AWvalid && sel_aw_timer;
    assign timer.AWaddr  = core.AWaddr;
    assign timer.AWid    = core.AWid;
    assign timer.AWlen   = core.AWlen;
    assign timer.AWsize  = core.AWsize;
    assign timer.AWburst = core.AWburst;

    // AW 握手
    assign core.AWready  = sel_aw_mem   ? mem.AWready   :
                           sel_aw_uart  ? uart.AWready  :
                           sel_aw_timer ? timer.AWready : 1'b0;

    // 路由 W 到 MEM
    assign mem.Wvalid   = core.Wvalid && sel_aw_mem;
    assign mem.Wdata    = core.Wdata;
    assign mem.Wstrb    = core.Wstrb;
    assign mem.Wlast    = core.Wlast;

    // 路由 W 到 UART
    assign uart.Wvalid  = core.Wvalid && sel_aw_uart;
    assign uart.Wdata   = core.Wdata;
    assign uart.Wstrb   = core.Wstrb;
    assign uart.Wlast   = core.Wlast;

    // 路由 W 到 TIMER
    assign timer.Wvalid = core.Wvalid && sel_aw_timer;
    assign timer.Wdata  = core.Wdata;
    assign timer.Wstrb  = core.Wstrb;
    assign timer.Wlast  = core.Wlast;

    // W 握手
    assign core.Wready  = sel_aw_mem   ? mem.Wready   :
                          sel_aw_uart  ? uart.Wready  :
                          sel_aw_timer ? timer.Wready : 1'b0;

    // ==========================================
    // 4. 写响应返回 (B)
    // ==========================================
    assign core.Bvalid = mem.Bvalid | uart.Bvalid | timer.Bvalid;
    assign core.Bresp  = mem.Bvalid ? mem.Bresp : (uart.Bvalid ? uart.Bresp : timer.Bresp);
    assign core.Bid    = mem.Bvalid ? mem.Bid   : (uart.Bvalid ? uart.Bid   : timer.Bid);

    assign mem.Bready   = core.Bready && mem.Bvalid;
    assign uart.Bready  = core.Bready && uart.Bvalid;
    assign timer.Bready = core.Bready && timer.Bvalid;

endmodule
