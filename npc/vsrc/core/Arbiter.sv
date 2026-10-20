module Arbiter #(parameter XLEN = 32)
(
    input  logic clk,
    input  logic rst_n,

    // 上游 IFU (只读)
    AXI4.Slave  ifu,
    // 上游 LSU (读写)
    AXI4.Slave  lsu,

    // 下游统一 AXI 接口 (连向系统 Xbar)
    AXI4.Master core
);

    // ==========================================
    // 1. 写通道无需仲裁 (只有 LSU 会发起因此直通)
    // ==========================================
    assign core.AWvalid = lsu.AWvalid;
    assign core.AWaddr  = lsu.AWaddr;
    assign core.AWid    = 4'd1; // 核心逻辑：LSU 的写请求打上 ID=1
    assign core.AWlen   = lsu.AWlen;
    assign core.AWsize  = lsu.AWsize;
    assign core.AWburst = lsu.AWburst;
    assign lsu.AWready  = core.AWready;

    assign core.Wvalid  = lsu.Wvalid;
    assign core.Wdata   = lsu.Wdata;
    assign core.Wstrb   = lsu.Wstrb;
    assign core.Wlast   = lsu.Wlast;
    assign lsu.Wready   = core.Wready;

    // ==========================================
    // 2. 读地址通道仲裁 (当前架构取指还不是瓶颈，load命令容易阻塞在下游，因此LSU 优先)
    // ==========================================
    wire lsu_ar_grant = lsu.ARvalid;
    wire ifu_ar_grant = ifu.ARvalid && !lsu.ARvalid;

    assign core.ARvalid = lsu_ar_grant | ifu_ar_grant;
    assign core.ARaddr  = lsu_ar_grant ? lsu.ARaddr : ifu.ARaddr;
    assign core.ARlen   = lsu_ar_grant ? lsu.ARlen  : ifu.ARlen;
    assign core.ARsize  = lsu_ar_grant ? lsu.ARsize : ifu.ARsize;
    assign core.ARburst = lsu_ar_grant ? lsu.ARburst: ifu.ARburst;
    
    // 核心逻辑：分配 ID
    assign core.ARid    = lsu_ar_grant ? 4'd1 : 4'd0; 

    assign lsu.ARready  = lsu_ar_grant ? core.ARready : 1'b0;
    assign ifu.ARready  = ifu_ar_grant ? core.ARready : 1'b0;

    // ==========================================
    // 3. 读数据通道路由 (根据 RID 分发)
    // ==========================================
    // 直接通过下游返回的 RID 进行解码，判断是给 IFU 还是 LSU
    assign lsu.Rvalid = core.Rvalid && (core.Rid == 4'd1);
    assign lsu.Rdata  = core.Rdata;
    assign lsu.Rresp  = core.Rresp;
    assign lsu.Rlast  = core.Rlast;
    
    assign ifu.Rvalid = core.Rvalid && (core.Rid == 4'd0);
    assign ifu.Rdata  = core.Rdata;
    assign ifu.Rresp  = core.Rresp;
    assign ifu.Rlast  = core.Rlast;

    assign core.Rready = (core.Rid == 4'd0) ? ifu.Rready :
                             (core.Rid == 4'd1) ? lsu.Rready : 1'b0;

    // ==========================================
    // 4. 写响应通道路由 (只有 LSU 发起)
    // ==========================================
    assign lsu.Bvalid = core.Bvalid && (core.Bid == 4'd1);
    assign lsu.Bresp  = core.Bresp;
    assign core.Bready = lsu.Bready;

endmodule
