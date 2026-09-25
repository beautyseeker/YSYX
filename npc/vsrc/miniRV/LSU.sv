import defs_pkg::*;
import "DPI-C" function void handle_mem_access_error(input int unsigned addr, input int unsigned mapped_addr);

module LSU #(parameter XLEN = 32)
(
    input logic                  clk,
    input logic                  rst_n,
    input logic [XLEN-1:0]       addr,
    input logic [XLEN-1:0]       store_data,
    input mem_size_e             mem_size,
    input mem_sign_e             mem_sign,
    input logic                  mem_write_en,
    input logic                  mem_read_en,
    input logic                  ifu_valid,

    output logic [XLEN-1:0]      load_data,
    output logic                 lsu_ready,

    AXI4.Master                  bus
);

    localparam BYTES_PER_WORD = XLEN / 8;
    localparam ALIGNED_WIDTH = $clog2(BYTES_PER_WORD);
    logic [ALIGNED_WIDTH-1:0] byte_offset;
    logic misaligned_access;
    assign byte_offset = addr[ALIGNED_WIDTH-1:0];

    function automatic logic [2:0] axi_size(input mem_size_e sz);
        unique case (sz)
            MEM_BYTE: axi_size = 3'b000;
            MEM_HALF: axi_size = 3'b001;
            default:  axi_size = 3'b010;
        endcase
    endfunction

    enum logic [1:0] {RD_IDLE, RD_WAIT_RESP} rd_cur, rd_next;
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

    enum logic [1:0] {WR_IDLE, WR_WAIT_RESP} wr_cur, wr_next;
    always_comb begin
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

            if (misaligned_access) begin
                // LSU 用 x_mask 已能正确完成非对齐访存，仅记录异常码供 trap 使用，不 abort 仿真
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
        end
    end

`ifdef PERF
`ifdef VERILATOR
    // 仿真专用性能计数器：Makefile PERF=1 且由 Verilator 编译时才包含。
    // 访存指令停在 IFU 的 HOLD 期间 mem_*_en 一直为高，直到 R/B 握手那拍，
    // 所以 mem_*_en 为高的拍数就是每次访存从发请求到完成的延迟（含两端）。
    logic [63:0] lsu_load_cnt;          // R 握手：取到数据
    logic [63:0] lsu_load_cycle_cnt;    // mem_read_en 为高的拍数
    logic [63:0] lsu_ar_stall_cnt;      // RD_IDLE && !ARready：读地址发不出去
    logic [63:0] lsu_r_stall_cnt;       // RD_WAIT_RESP && !Rvalid：等读数据
    logic [63:0] lsu_store_cnt;         // B 握手：写完成
    logic [63:0] lsu_store_cycle_cnt;   // mem_write_en 为高的拍数
    logic [63:0] lsu_aw_w_cycle_cnt;    // WR_IDLE 阶段（含 AW/W 握手拍）
    logic [63:0] lsu_b_stall_cnt;       // WR_WAIT_RESP && !Bvalid：等写响应
    logic [63:0] lsu_load_region_cnt    [PERF_NR_REGION];
    logic [63:0] lsu_load_region_cycle  [PERF_NR_REGION];
    logic [63:0] lsu_store_region_cnt   [PERF_NR_REGION];
    logic [63:0] lsu_store_region_cycle [PERF_NR_REGION];

    perf_region_e lsu_region;
    assign lsu_region = perf_region(addr);

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            lsu_load_cnt        <= '0;
            lsu_load_cycle_cnt  <= '0;
            lsu_ar_stall_cnt    <= '0;
            lsu_r_stall_cnt     <= '0;
            lsu_store_cnt       <= '0;
            lsu_store_cycle_cnt <= '0;
            lsu_aw_w_cycle_cnt  <= '0;
            lsu_b_stall_cnt     <= '0;
            for (int i = 0; i < PERF_NR_REGION; i++) begin
                lsu_load_region_cnt[i]    <= '0;
                lsu_load_region_cycle[i]  <= '0;
                lsu_store_region_cnt[i]   <= '0;
                lsu_store_region_cycle[i] <= '0;
            end
        end else begin
            if (mem_read_en) begin
                lsu_load_cycle_cnt <= lsu_load_cycle_cnt + 1;
                lsu_load_region_cycle[lsu_region] <= lsu_load_region_cycle[lsu_region] + 1;
                if (rd_cur == RD_IDLE && !bus.ARready)
                    lsu_ar_stall_cnt <= lsu_ar_stall_cnt + 1;
            end
            if (rd_cur == RD_WAIT_RESP) begin
                if (bus.Rvalid) begin
                    lsu_load_cnt <= lsu_load_cnt + 1;
                    lsu_load_region_cnt[lsu_region] <= lsu_load_region_cnt[lsu_region] + 1;
                end else
                    lsu_r_stall_cnt <= lsu_r_stall_cnt + 1;
            end
            if (mem_write_en) begin
                lsu_store_cycle_cnt <= lsu_store_cycle_cnt + 1;
                lsu_store_region_cycle[lsu_region] <= lsu_store_region_cycle[lsu_region] + 1;
                if (wr_cur == WR_IDLE)
                    lsu_aw_w_cycle_cnt <= lsu_aw_w_cycle_cnt + 1;
            end
            if (wr_cur == WR_WAIT_RESP) begin
                if (bus.Bvalid) begin
                    lsu_store_cnt <= lsu_store_cnt + 1;
                    lsu_store_region_cnt[lsu_region] <= lsu_store_region_cnt[lsu_region] + 1;
                end else
                    lsu_b_stall_cnt <= lsu_b_stall_cnt + 1;
            end
        end
    end
`endif
`endif

endmodule
