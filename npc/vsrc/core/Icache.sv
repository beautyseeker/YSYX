import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;
`endif
`endif

module Icache #(
    parameter SIZE = 4,     // Cache块大小
    parameter LINES  = 16,  // Cache总块数
    parameter XLEN = 32,  // 总线位宽
    parameter WAYS = 1   // 相联度：WAYS=1默认直接映射, WAYS=LINES为全相连
)
(
    input  logic              clk,
    input  logic              rst_n,

    input  logic              addr_valid,
    input  logic [XLEN-1:0]   addr,
    input  logic              inst_ready,

    output logic              cache_ready,
    output logic              inst_valid,
    output logic [XLEN-1:0]   inst,

`ifdef PERF
`ifdef VERILATOR
    // 性能统计接口
    output logic [63:0]       perf_blk  [IC_NR_CNT],
    output logic [63:0]       perf_hist [HIST_NR_BUCKET],
`endif
`endif

    AXI4.Master bus
);

    // =========================================================
    // 1. Cache 参数
    // =========================================================

    localparam SETS       = LINES / WAYS;
    localparam OFFSET_BITS = $clog2(SIZE);
    localparam INDEX_BITS  = (SETS <= 1) ? 0 : $clog2(SETS);
    localparam TAG_BITS    = XLEN - OFFSET_BITS - INDEX_BITS;

    // 避免 WAYS=1 或 SETS=1 时出现零宽度信号
    localparam WAY_BITS = (WAYS <= 1) ? 1 : $clog2(WAYS);
    localparam IDX_BITS = (INDEX_BITS <= 0) ? 1 : INDEX_BITS;

    // =========================================================
    // 2. Cache 存储结构
    // cache[组号][路号]
    // =========================================================

    typedef struct packed {
        logic                  valid;
        logic [TAG_BITS-1:0]   tag;
        logic [SIZE*8-1:0]     data;
    } icache_entry;

    icache_entry cache [0:SETS-1][0:WAYS-1];

    // 每组独立维护一个 Round-Robin 替换指针
    logic [WAY_BITS-1:0] repl [0:SETS-1];

    // =========================================================
    // 3. 地址拆分
    // =========================================================

    logic [TAG_BITS-1:0]    tag, tag_r;
    logic [IDX_BITS-1:0]    idx, idx_r;
    logic [OFFSET_BITS-1:0] offset, offset_r;

    logic [XLEN-1:0] addr_r;
    logic [XLEN-1:0] inst_r;

    // SETS=1 时没有实际 Index 位，支持全相连配置
    generate
        if (INDEX_BITS == 0) begin : g_no_index
            assign {tag, offset} = addr;
            assign {tag_r, offset_r} = addr_r;
            assign idx   = '0;
            assign idx_r = '0;
        end
        else begin : g_index
            assign {tag, idx, offset} = addr;
            assign {tag_r, idx_r, offset_r} = addr_r;
        end
    endgenerate

    // 保留原有 0x2/0x3 窗口，并缓存 SoC 的 128 MiB SDRAM。
    // 请求分类与回填必须使用同一地址规则。
    function automatic logic is_cacheable(input logic [XLEN-1:0] a);
        return (a[31:28] == 4'h2) || (a[31:28] == 4'h3) ||
               ((a >= 32'ha000_0000) && (a < 32'ha800_0000));
    endfunction

    logic cacheable;
    assign cacheable = is_cacheable(addr);

    // =========================================================
    // 4. 组内并行查找逻辑
    // =========================================================

    logic lookup_hit;
    logic [WAY_BITS-1:0] lookup_hit_way;
    logic [WAY_BITS-1:0] lookup_victim_way;
    logic [XLEN-1:0] lookup_data;

    logic invalid_found;

    always_comb begin
        // 默认未命中
        lookup_hit      = 1'b0;
        lookup_hit_way  = '0;
        lookup_data     = '0;

        // 默认采用 Round-Robin 指针指定的路
        lookup_victim_way = repl[idx];
        invalid_found     = 1'b0;

        // 遍历组内所有 Way
        for (int w = 0; w < WAYS; w++) begin

            // 查找 Tag 命中
            if (cache[idx][w].valid &&
                cache[idx][w].tag == tag &&
                !lookup_hit) begin

                lookup_hit     = 1'b1;
                lookup_hit_way = WAY_BITS'(w);
                lookup_data    = cache[idx][w].data;
            end

            // 优先寻找第一个无效 Way
            if (!cache[idx][w].valid && !invalid_found) begin
                lookup_victim_way = WAY_BITS'(w);
                invalid_found     = 1'b1;
            end
        end
    end

    // =========================================================
    // 5. 锁存的查找结果
    // =========================================================

    logic hit_r;
    logic [WAY_BITS-1:0] hit_way_r, victim_way_r;
    logic [XLEN-1:0] cache_data_r;

    // =========================================================
    // 6. FSM
    // =========================================================

    typedef enum logic [2:0] {
        IDLE,
        LOOKUP,
        AXI_REQ,
        AXI_RESP,
        RESP
    } state_t;

    state_t current, next;

    always_comb begin
        next = current;

        unique case (current)

            IDLE: begin
                if (addr_valid && cache_ready)
                    next = cacheable ? LOOKUP : AXI_REQ;
            end

            LOOKUP: begin
                if (hit_r)
                    next = RESP;
                else
                    next = AXI_REQ;
            end

            AXI_REQ: begin
                if (bus.ARvalid && bus.ARready)
                    next = AXI_RESP;
            end

            AXI_RESP: begin
                if (bus.Rvalid && bus.Rready)
                    next = RESP;
            end

            RESP: begin
                if (inst_ready)
                    next = IDLE;
            end

            default: next = IDLE;

        endcase
    end

    // =========================================================
    // 7. 时序逻辑：查找、替换、回填和指令返回
    // =========================================================

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin

            current      <= IDLE;
            hit_r        <= 1'b0;
            hit_way_r    <= '0;
            victim_way_r <= '0;

            addr_r       <= '0;
            inst_r       <= '0;
            cache_data_r <= '0;

            for (int s = 0; s < SETS; s++) begin
                repl[s] <= '0;

                for (int w = 0; w < WAYS; w++) begin
                    cache[s][w].valid <= 1'b0;
                end
            end

        end
        else begin

            current <= next;

            unique case (current)

                // -------------------------------------------------
                // IDLE：接收 IFU 地址，完成组内 Tag 比较
                // -------------------------------------------------

                IDLE: begin
                    if (addr_valid && cache_ready) begin

                        addr_r <= addr;

                        if (cacheable) begin

                            hit_r        <= lookup_hit;
                            hit_way_r    <= lookup_hit_way;
                            cache_data_r <= lookup_data;

                            // 锁存本次未命中时的替换目标
                            victim_way_r <= lookup_victim_way;

                        end
                        else begin
                            hit_r <= 1'b0;
                        end
                    end
                end

                // -------------------------------------------------
                // LOOKUP：命中则返回 Cache 数据
                // -------------------------------------------------

                LOOKUP: begin
                    if (hit_r)
                        inst_r <= cache_data_r;
                end

                // -------------------------------------------------
                // AXI_REQ：等待 AXI 地址握手
                // -------------------------------------------------

                AXI_REQ: begin
                end

                // -------------------------------------------------
                // AXI_RESP：接收 AXI 数据，必要时进行 Cache 回填
                // -------------------------------------------------

                AXI_RESP: begin
                    if (bus.Rvalid && bus.Rready) begin

                        inst_r <= bus.Rdata;

                        // 旁路访问不进行 Cache 回填
                        if (is_cacheable(addr_r)) begin

                            // 回填到选定的组和 Way
                            cache[idx_r][victim_way_r].valid <= 1'b1;
                            cache[idx_r][victim_way_r].tag   <= tag_r;
                            cache[idx_r][victim_way_r].data  <= bus.Rdata;

                            // 更新该组的 Round-Robin 替换指针
                            if (victim_way_r == WAYS - 1)
                                repl[idx_r] <= '0;
                            else
                                repl[idx_r] <= victim_way_r + 1'b1;

                        end
                    end
                end

                // -------------------------------------------------
                // RESP：等待 IFU 接收指令
                // -------------------------------------------------

                RESP: begin
                end

                default: begin
                end

            endcase
        end
    end

    // =========================================================
    // 8. IFU 握手接口
    // =========================================================

    assign cache_ready = (current == IDLE);
    assign inst_valid  = (current == RESP);
    assign inst        = inst_r;

`ifdef VERILATOR
    // Complete request stream for cachesim; independent of PERF/ITRACE rings.
    // Capture the actual accepted request, including ebreak and unretired fetches.
    integer pc_trace_fd = 0;
    string pc_trace_path;
    initial begin
        if ($value$plusargs("icache_trace=%s", pc_trace_path)) begin
            pc_trace_fd = $fopen(pc_trace_path, "w");
            if (pc_trace_fd == 0)
                $fatal(1, "cannot open icache trace: %s", pc_trace_path);
            $fdisplay(pc_trace_fd,
                "# icache block_size=%0d lines=%0d ways=%0d policy=rr cacheable=soc",
                SIZE, LINES, WAYS);
        end
    end
    always @(posedge clk) begin
        if (rst_n && pc_trace_fd != 0 && addr_valid && cache_ready)
            $fdisplay(pc_trace_fd, "%08x", addr);
    end
    final begin
        if (pc_trace_fd != 0) $fclose(pc_trace_fd);
    end
`endif

    // =========================================================
    // 9. AXI 读通道
    // 单拍读取一个 XLEN 位数据
    // =========================================================

    assign bus.ARaddr  = addr_r;
    assign bus.ARvalid = (current == AXI_REQ);
    assign bus.ARid    = '0;
    assign bus.ARlen   = '0;
    assign bus.ARsize  = 3'b010;
    assign bus.ARburst = 2'b01;

    assign bus.Rready  = (current == AXI_RESP);

    // =========================================================
    // 10. AXI 写通道：Icache 不使用
    // =========================================================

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

`ifdef PERF
`ifdef VERILATOR

    // ---------------------------------------------------------
    // 五态分解 + 命中 / 缺失 / 旁路
    // ---------------------------------------------------------

    perf_ctr u_inst_cnt (
        .clk, .rst_n,
        .inc(current == IDLE && addr_valid && cache_ready),
        .val(perf_blk[IC_INST_CNT])
    );

    perf_ctr u_hit_cnt (
        .clk, .rst_n,
        .inc(current == LOOKUP && hit_r),
        .val(perf_blk[IC_HIT_CNT])
    );

    perf_ctr u_miss_cnt (
        .clk, .rst_n,
        .inc(current == LOOKUP && !hit_r),
        .val(perf_blk[IC_MISS_CNT])
    );

    perf_ctr u_bypass_cnt (
        .clk, .rst_n,
        .inc(current == IDLE && addr_valid &&
             cache_ready && !cacheable),
        .val(perf_blk[IC_BYPASS_CNT])
    );

    perf_ctr u_idle_cyc (
        .clk, .rst_n,
        .inc(current == IDLE),
        .val(perf_blk[IC_IDLE_CYC])
    );

    perf_ctr u_lookup_cyc (
        .clk, .rst_n,
        .inc(current == LOOKUP),
        .val(perf_blk[IC_LOOKUP_CYC])
    );

    perf_ctr u_ar_cyc (
        .clk, .rst_n,
        .inc(current == AXI_REQ),
        .val(perf_blk[IC_AR_CYC])
    );

    perf_ctr u_r_cyc (
        .clk, .rst_n,
        .inc(current == AXI_RESP),
        .val(perf_blk[IC_R_CYC])
    );

    perf_ctr u_resp_cyc (
        .clk, .rst_n,
        .inc(current == RESP),
        .val(perf_blk[IC_RESP_CYC])
    );

    // ---------------------------------------------------------
    // AMAT 访问拍数分类
    // ---------------------------------------------------------

    logic acc_cacheable;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            acc_cacheable <= 1'b0;
        else if (current == IDLE &&
                 addr_valid && cache_ready)
            acc_cacheable <= cacheable;
    end

    wire acc_busy =
        (current == IDLE && addr_valid && cache_ready) ||
        (current != IDLE);

    wire acc_cbl =
        acc_busy &&
        ((current == IDLE) ? cacheable : acc_cacheable);

    // IDLE 握手拍直接使用当前组合查找结果；
    // 后续状态使用已经锁存的 hit_r。
    wire acc_hit =
        acc_cbl &&
        ((current == IDLE) ? lookup_hit : hit_r);

    perf_ctr u_cbl_cyc (
        .clk, .rst_n,
        .inc(acc_cbl),
        .val(perf_blk[IC_CBL_CYC])
    );

    perf_ctr u_hit_cyc (
        .clk, .rst_n,
        .inc(acc_hit),
        .val(perf_blk[IC_HIT_CYC])
    );

    perf_ctr u_byp_cyc (
        .clk, .rst_n,
        .inc(acc_busy && !acc_cbl),
        .val(perf_blk[IC_BYPASS_CYC])
    );

    // RESP 是等待 IFU 接收指令的状态
    perf_ctr u_resp_cbl_cyc (
        .clk, .rst_n,
        .inc(acc_cbl && current == RESP),
        .val(perf_blk[IC_RESP_CBL_CYC])
    );

    perf_ctr u_resp_hit_cyc (
        .clk, .rst_n,
        .inc(acc_hit && current == RESP),
        .val(perf_blk[IC_RESP_HIT_CYC])
    );

    // ---------------------------------------------------------
    // TMT：缺失访问额外产生的 AXI 等待拍数
    // ---------------------------------------------------------

    perf_ctr u_tmt_cyc (
        .clk, .rst_n,
        .inc(acc_cbl && !acc_hit &&
             (current == AXI_REQ || current == AXI_RESP)),
        .val(perf_blk[IC_MISS_STALL_CYC])
    );

    // ---------------------------------------------------------
    // AXI 事务延迟直方图
    // ---------------------------------------------------------

    logic [3:0] axi_lat;
    logic [2:0] axi_lat_bucket;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            axi_lat <= 4'd0;
        else if (current == AXI_REQ && bus.ARready)
            axi_lat <= 4'd1;
        else if (current == AXI_RESP &&
                 !(bus.Rvalid && bus.Rready))
            axi_lat <= axi_lat + 4'd1;
    end

    assign axi_lat_bucket =
        (axi_lat >= 4'd8) ? 3'd7 : (axi_lat[2:0] - 3'd1);

    for (genvar i = 0; i < HIST_NR_BUCKET; i++) begin : g_lat

        perf_ctr u_lat (
            .clk, .rst_n,
            .inc(current == AXI_RESP &&
                 bus.Rvalid && bus.Rready &&
                 axi_lat_bucket == 3'(i)),
            .val(perf_hist[i])
        );

    end

`endif
`endif

endmodule
