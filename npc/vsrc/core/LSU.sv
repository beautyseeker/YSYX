import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;   // 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在
`endif
`endif
`ifndef SYNTHESIS   // DPI-C 只存在于仿真进程, 综合期剥离（见 yosys-sta/fmax/README.md）
import "DPI-C" function void handle_mem_access_error(input int unsigned addr, input int unsigned mapped_addr);
`endif

module LSU #(parameter XLEN = 32)
(
    input logic                  clk,
    input logic                  rst_n,
    input logic [XLEN-1:0]       addr,
    input logic [XLEN-1:0]       store_data,
    input defs_pkg::mem_size_e   mem_size,   // 端口类型必须全限定, 见 yosys-sta/fmax/README.md §前提3
    input defs_pkg::mem_sign_e   mem_sign,
    input logic                  mem_write_en,
    input logic                  mem_read_en,
    input logic                  ifu_valid,

    output logic [XLEN-1:0]      load_data,
    output logic                 lsu_ready,
`ifdef PERF
`ifdef VERILATOR
    // 本模块自己的计数器块（只暴露数值，不含任何格式/名字）；索引见 perf_pkg.sv
    output logic [63:0]          perf_blk [LSU_NR_CNT],
    // 延迟直方图（P2.2）：独立小数组，桶号是模块本地 0..HIST_NR_BUCKET-1
    output logic [63:0]          perf_hist [HIST_NR_BUCKET],
`endif
`endif

    AXI4.Master                  bus
);

    localparam BYTES_PER_WORD = XLEN / 8;
    localparam ALIGNED_WIDTH = $clog2(BYTES_PER_WORD);
    logic [ALIGNED_WIDTH-1:0] byte_offset;
    logic misaligned_access;
    assign byte_offset = addr[ALIGNED_WIDTH-1:0];

    function automatic logic [2:0] axi_size(input defs_pkg::mem_size_e sz);
        unique case (sz)
            MEM_BYTE: axi_size = 3'b000;
            MEM_HALF: axi_size = 3'b001;
            default:  axi_size = 3'b010;
        endcase
    endfunction

    // 两个状态枚举都必须在首次引用前声明（yosys 内建前端不做前向引用）
    enum logic [1:0] {RD_IDLE, RD_WAIT_RESP} rd_cur, rd_next;
    enum logic [1:0] {WR_IDLE, WR_WAIT_RESP} wr_cur, wr_next;
    logic aw_done, w_done;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            aw_done <= 1'b0;
            w_done  <= 1'b0;
        end else begin
            if (wr_cur == WR_IDLE) begin
                if (bus.AWvalid && bus.AWready) aw_done <= 1'b1;
                if (bus.Wvalid  && bus.Wready)  w_done  <= 1'b1;
            end
            if (wr_cur == WR_WAIT_RESP && bus.Bvalid && bus.Bready) begin
                aw_done <= 1'b0;
                w_done  <= 1'b0;
            end
        end
    end

    always_comb begin
        rd_next = rd_cur;   // 显式保持：条件不满足时不推进, 也避免综合出锁存器
        case(rd_cur)
            RD_IDLE: begin
                if(bus.ARvalid && bus.ARready) begin
                    rd_next = RD_WAIT_RESP;
                end
            end
            RD_WAIT_RESP: begin
                if(bus.Rvalid && bus.Rready) begin
                    rd_next = RD_IDLE;
                end
            end
            default: begin
                rd_next = RD_IDLE;
            end
        endcase
    end

    always_comb begin
        wr_next = wr_cur;   // 同上
        case(wr_cur)
            WR_IDLE: begin
                if ((bus.AWvalid && bus.AWready || aw_done) &&
                    (bus.Wvalid  && bus.Wready  || w_done)) begin
                    wr_next = WR_WAIT_RESP;
                end
            end
            WR_WAIT_RESP: begin
                if (bus.Bvalid && bus.Bready)
                    wr_next = WR_IDLE;
            end
            default: wr_next = WR_IDLE;
        endcase
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if(!rst_n) begin
            rd_cur <= RD_IDLE;
            wr_cur <= WR_IDLE;
        end
        else begin
            rd_cur <= rd_next;
            wr_cur <= wr_next;
        end
    end

    assign bus.ARaddr = addr;
    assign bus.ARvalid = mem_read_en && (rd_cur == RD_IDLE);
    assign bus.ARid    = '0;
    assign bus.ARlen   = '0;
    assign bus.ARsize  = axi_size(mem_size);
    assign bus.ARburst = 2'b01;
    assign bus.Rready  = (rd_cur == RD_WAIT_RESP);

    assign bus.AWaddr  = addr;
    assign bus.AWvalid = mem_write_en && (wr_cur == WR_IDLE) && !aw_done;
    assign bus.AWid    = '0;
    assign bus.AWlen   = '0;
    assign bus.AWsize  = axi_size(mem_size);
    assign bus.AWburst = 2'b01;
    assign bus.Wdata   = store_data << (byte_offset * 8);
    assign bus.Wvalid  = mem_write_en &&  (wr_cur == WR_IDLE) && !w_done;
    assign bus.Wlast   = 1'b1;
    assign bus.Bready  = (wr_cur == WR_WAIT_RESP);

    assign lsu_ready =
        (wr_cur == WR_WAIT_RESP && bus.Bvalid && bus.Bready) ||
        (rd_cur == RD_WAIT_RESP && bus.Rvalid && bus.Rready);

    logic [7:0] target_byte;
    logic [15:0] target_half;
    // 数据切片与符号扩展, 取决于访存指令的mem_size和byte_offset
    always_comb begin : mask_and_store_assign
        bus.Wstrb   = 4'b0000;
        target_byte = 8'b0;
        target_half = 16'b0;
        unique case (mem_size)
            MEM_BYTE: begin
                unique case (byte_offset)
                    2'b00: begin bus.Wstrb = 4'b0001; target_byte = bus.Rdata[7:0]; end
                    2'b01: begin bus.Wstrb = 4'b0010; target_byte = bus.Rdata[15:8]; end
                    2'b10: begin bus.Wstrb = 4'b0100; target_byte = bus.Rdata[23:16]; end
                    2'b11: begin bus.Wstrb = 4'b1000; target_byte = bus.Rdata[31:24]; end
                endcase
                load_data = mem_sign ? 32'($signed(target_byte)) : 32'($unsigned(target_byte)); 
            end
            MEM_HALF: begin
                unique case (byte_offset[1])
                    1'b0: begin bus.Wstrb = 4'b0011; target_half = bus.Rdata[15:0]; end
                    1'b1: begin bus.Wstrb = 4'b1100; target_half = bus.Rdata[31:16]; end
                endcase
                load_data = mem_sign ? 32'($signed(target_half)) : 32'($unsigned(target_half)); 
            end
            MEM_WORD: begin
                bus.Wstrb = 4'b1111;
                load_data = bus.Rdata[31:0];
            end
            default: begin
                bus.Wstrb = 4'b1111;
                load_data = bus.Rdata;
            end
        endcase
    end

    always_comb begin : unaligned_check
        misaligned_access = 1'b0;
        if (mem_read_en || mem_write_en) begin
            case (mem_size)
                MEM_HALF: if (byte_offset[0] != 1'b0) misaligned_access = 1'b1;
                MEM_WORD: if (byte_offset != 2'b00)   misaligned_access = 1'b1;
                default: ;
            endcase

            // 非对齐访存已由 Wstrb/移位正确完成, 下面三条只是仿真期告警/报错, 综合期剥离
`ifndef SYNTHESIS
            if (misaligned_access) begin
                $warning("MISALIGNED access at addr=0x%08x", addr);
            end
            if(bus.Rresp != 2'b00) begin
                $error("AXI4 Master LSU got read error code:%x at addr=0x%08x", 
                bus.Rresp, bus.ARaddr, bus.Rdata);
            end
            if(bus.Bresp != 2'b00) begin
                $error("AXI4 Master LSU got write error code:%x at addr=0x%08x", 
                bus.Bresp, bus.AWaddr, bus.Wdata);
            end
`endif
        end
    end

`ifdef PERF
`ifdef VERILATOR

    perf_region_e lsu_region;
    assign lsu_region = perf_region(addr);

    perf_ctr u_load_cnt (.clk, .rst_n, .inc(rd_cur == RD_WAIT_RESP && bus.Rvalid), .val(perf_blk[LSU_LOAD_CNT]));
    perf_ctr u_load_cyc (.clk, .rst_n, .inc(mem_read_en),                          .val(perf_blk[LSU_LOAD_CYC]));
    perf_ctr u_ar_stall (.clk, .rst_n, .inc(mem_read_en && rd_cur == RD_IDLE && !bus.ARready),
                         .val(perf_blk[LSU_AR_STALL]));
    perf_ctr u_r_stall  (.clk, .rst_n, .inc(rd_cur == RD_WAIT_RESP && !bus.Rvalid), .val(perf_blk[LSU_R_STALL]));
    perf_ctr u_store_cnt(.clk, .rst_n, .inc(wr_cur == WR_WAIT_RESP && bus.Bvalid), .val(perf_blk[LSU_STORE_CNT]));
    perf_ctr u_store_cyc(.clk, .rst_n, .inc(mem_write_en),                         .val(perf_blk[LSU_STORE_CYC]));
    perf_ctr u_aw_w_cyc (.clk, .rst_n, .inc(mem_write_en && wr_cur == WR_IDLE),    .val(perf_blk[LSU_AW_W_CYC]));
    perf_ctr u_b_stall  (.clk, .rst_n, .inc(wr_cur == WR_WAIT_RESP && !bus.Bvalid), .val(perf_blk[LSU_B_STALL]));

    for (genvar i = 0; i < PERF_NR_REGION; i++) begin : g_rgn
        perf_ctr u_ld_cnt (.clk, .rst_n, .inc(rd_cur == RD_WAIT_RESP && bus.Rvalid && lsu_region == i),
                           .val(perf_blk[LSU_LD_RGN_CNT + i]));
        perf_ctr u_ld_cyc (.clk, .rst_n, .inc(mem_read_en && lsu_region == i),
                           .val(perf_blk[LSU_LD_RGN_CYC + i]));
        perf_ctr u_st_cnt (.clk, .rst_n, .inc(wr_cur == WR_WAIT_RESP && bus.Bvalid && lsu_region == i),
                           .val(perf_blk[LSU_ST_RGN_CNT + i]));
        perf_ctr u_st_cyc (.clk, .rst_n, .inc(mem_write_en && lsu_region == i),
                           .val(perf_blk[LSU_ST_RGN_CYC + i]));
    end

    // load 延迟直方图（P2.2）：AR 握手起算、R 回来那拍取值（桶语义见 perf_pkg.sv 的 HIST 段）。
    // 与 LSU_LOAD_CNT 同拍完成 → Σ桶 == LSU_LOAD_CNT（校验 14）。
    logic [3:0] load_lat;
    logic [2:0] load_lat_bucket;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)                                              load_lat <= 4'd0;
        else if (rd_cur == RD_IDLE && mem_read_en && bus.ARready) load_lat <= 4'd1;
        else if (rd_cur == RD_WAIT_RESP && !bus.Rvalid)           load_lat <= load_lat + 4'd1;
    end
    assign load_lat_bucket = (load_lat >= 4'd8) ? 3'd7 : (load_lat[2:0] - 3'd1);

    for (genvar i = 0; i < HIST_NR_BUCKET; i++) begin : g_lat
        perf_ctr u_lat (.clk, .rst_n,
                        .inc(rd_cur == RD_WAIT_RESP && bus.Rvalid && bus.Rready &&
                             load_lat_bucket == 3'(i)),
                        .val(perf_hist[i]));
    end
`endif
`endif
endmodule
