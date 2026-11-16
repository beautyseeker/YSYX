// Icache 形式化验证顶层
module Icache_formal #(
    parameter int          CNT       = 32,          // 与 ysyx_26020061 里的例化一致
    parameter int          MEM_IDX_W = 10,          // 1K 字存储空间：32 个 set × 32 个 tag 别名
    parameter logic [19:0] ADDR_HI   = 20'h3_0000,  // 可缓存窗口 0x3000_0000（MROM/Flash 区）
    parameter logic [19:0] ADDR_HI_SDRAM = 20'ha_0000, // 可缓存 SDRAM 窗口
    parameter logic [19:0] ADDR_HI_BYPASS = 20'h8_0000  // 不可缓存窗口 0x8000_0000（NPC 实际取指区）
) (
    input logic        clk,

    // CPU 侧激励：形式化工具逐拍遍历所有取值，不需要写 testbench
    input logic        req_valid,
    input logic [31:0] req_addr,
    input logic        resp_ready,

    // 内存侧随机延迟开关（讲义里的 block 信号）：置 1 表示该通道本拍被拖住
    input logic        block_arready,
    input logic        block_rvalid
);

    localparam int WORDS = 1 << MEM_IDX_W;   // 存储器字数

    // ---------------- ⓪ 复位：形式化工具不会自动复位，前 4 拍拉低，之后常高 ----------------
    logic [3:0] rst_cnt;
    logic       rst_n;

    initial rst_cnt = 4'd0;
    always_ff @(posedge clk) if (rst_cnt != 4'hF) rst_cnt <= rst_cnt + 4'd1;
    assign rst_n = (rst_cnt == 4'hF);

    // ---------------- ① 存储器：DUT 与 REF 共用同一块，全程只读（无写使能） ----------------
    logic [31:0] mem [0:WORDS-1];

    // ---------------- ② DUT ----------------
    AXI4 axi (clk);

    logic        cache_ready, inst_valid;
    logic [31:0] inst;

    Icache #(.SIZE(4), .LINES(CNT), .XLEN(32)) dut (
        .clk        (clk),
        .rst_n      (rst_n),
        .addr_valid (req_valid),
        .addr       (req_addr),
        .inst_ready (resp_ready),
        .cache_ready(cache_ready),
        .inst_valid (inst_valid),
        .inst       (inst),
        .bus        (axi)
    );

    // ---------------- ③ AXI 从机模型：只有读通道，握手可被 block 随机拖住 ----------------
    typedef enum logic {SLAVE_IDLE, SLAVE_RESP} slave_state_e;
    slave_state_e slave_state;
    logic [31:0]  ar_addr_r;
    logic [3:0]   ar_id_r;

    wire slave_idle = (slave_state == SLAVE_IDLE);

    // arready_ok / rvalid_ok 自己算，再与 ~block 相与：合法但随时可能延迟一拍
    assign axi.ARready =  slave_idle & ~block_arready;
    assign axi.Rvalid  = ~slave_idle & ~block_rvalid;
    assign axi.Rdata   = mem[ar_addr_r[MEM_IDX_W+1:2]];   // 缺失时从存储器取数
    assign axi.Rid     = ar_id_r;
    assign axi.Rresp   = 2'b00;
    assign axi.Rlast   = 1'b1;

    // 写通道一律应答但从不产生响应，配合 ⑤ 的只读断言
    assign axi.AWready = 1'b1;
    assign axi.Wready  = 1'b1;
    assign axi.Bvalid  = 1'b0;
    assign axi.Bresp   = 2'b00;
    assign axi.Bid     = '0;

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            slave_state <= SLAVE_IDLE;
            ar_addr_r   <= '0;
            ar_id_r     <= '0;
        end 
        else if (slave_idle) begin
            if (axi.ARvalid && axi.ARready) begin
                ar_addr_r   <= axi.ARaddr;
                ar_id_r     <= axi.ARid;
                slave_state <= SLAVE_RESP;
            end
        end 
        else if (axi.Rvalid && axi.Rready) begin
            slave_state <= SLAVE_IDLE;
        end
    end

    // ---------------- ④ REF：同一请求直接读存储器（零延迟），用状态机对齐 DUT 的响应时刻 ----------------
    typedef enum logic {REF_IDLE, REF_WAIT} ref_state_e;
    ref_state_e  ref_state;
    logic [31:0] ref_data_q;     // 请求发出时暂存 REF 结果：DUT 的响应要等几拍才来
    logic        miss_inflight;  // 本次请求是否走了 AXI（用于区分命中/缺失）

    wire req_accept = req_valid && cache_ready;

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            ref_state     <= REF_IDLE;
            ref_data_q    <= '0;
            miss_inflight <= 1'b0;
        end else if (ref_state == REF_IDLE) begin
            if (req_accept) begin
                ref_data_q    <= mem[req_addr[MEM_IDX_W+1:2]];  // REF 无延迟，请求当拍即有数据
                miss_inflight <= 1'b0;
                ref_state     <= REF_WAIT;
            end
        end else begin
            if (axi.ARvalid && axi.ARready) miss_inflight <= 1'b1;  // 该请求发生了缺失
            if (inst_valid && resp_ready)   ref_state     <= REF_IDLE;
        end
    end

    // ---------------- ⑤ 断言：只检查读请求返回的结果 ----------------
    always_ff @(posedge clk) begin
        if (rst_n) begin
            // 核心性质：DUT 吐出数据时，必须等于 REF 在同一地址读到的数据
            if (ref_state == REF_WAIT && inst_valid)
                assert (inst == ref_data_q);

            // 响应必须对应一次尚未完成的请求，不能凭空 valid
            assert (!inst_valid || ref_state == REF_WAIT);

            // 请求不丢失也不重复响应：DUT 空闲 ⟺ REF 没有在等响应。
            // 这条同时把 REF 状态机与 DUT 状态钉在一起，归纳证明才成立
            assert (cache_ready == (ref_state == REF_IDLE));

            // Icache 是只读的：写通道必须始终沉默
            assert (!axi.AWvalid && !axi.Wvalid);

            // 地址窗口与对齐约束：遍历 Flash、SDRAM（可缓存）与 PSRAM（bypass），
            // 段内地址全自由；窗口只取一段连续空间是为了让"同一块存储器"不被别名掩盖
            assume (req_addr[31:12] == ADDR_HI || req_addr[31:12] == ADDR_HI_SDRAM ||
                    req_addr[31:12] == ADDR_HI_BYPASS);
            assume (req_addr[1:0] == 2'b00);
        end
    end

    // ---------------- ⑥ 覆盖：没有 cover，工具可能永远只走命中路径 ----------------
    logic resp_done_d;   // 上一拍刚完成一次取指
    always_ff @(posedge clk) resp_done_d <= rst_n && inst_valid && resp_ready;

    // 请求地址是否落在可缓存区（与 DUT 的 cacheable 判据一致；取指当拍判断）
    wire req_sdram = (req_addr >= 32'ha000_0000) && (req_addr < 32'ha800_0000);
    wire req_cacheable = (req_addr[31:28] == 4'h2) || (req_addr[31:28] == 4'h3) || req_sdram;
    logic req_sdram_r;
    always_ff @(posedge clk) begin
        if (!rst_n) req_sdram_r <= 1'b0;
        else if (req_accept) req_sdram_r <= req_sdram;
    end

    always_ff @(posedge clk) begin
        if (rst_n) begin
            cover_hit        : cover (inst_valid && !miss_inflight);  // 命中取指
            cover_miss       : cover (inst_valid &&  miss_inflight);  // 缺失取指
            cover_sdram_hit  : cover (inst_valid && !miss_inflight && req_sdram_r);
            cover_sdram_miss : cover (inst_valid &&  miss_inflight && req_sdram_r);
            cover_bypass     : cover (req_accept && !req_cacheable);  // 不可缓存取指（bypass）
            cover_axi_stall  : cover (miss_inflight && !axi.ARready); // AR 被拖住
            cover_resp_stall : cover (inst_valid && !resp_ready);     // 上游不接收
            cover_back2back  : cover (resp_done_d && req_accept);     // 背靠背请求
        end
    end
endmodule
