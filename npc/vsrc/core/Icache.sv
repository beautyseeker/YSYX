import defs_pkg::*;
`ifdef PERF
`ifdef VERILATOR
import perf_pkg::*;   // 双锁：PERF=统计开关；VERILATOR=只准在仿真里存在
`endif
`endif

module Icache #(BYTES=4, CNT=16, XLEN=32)
(
    input  logic              clk,
    input  logic              rst_n,

    input  logic              addr_valid,
    input  logic [XLEN-1 : 0] addr, // from IFU
    input  logic              inst_ready,

    output logic              cache_ready,
    output logic              inst_valid,
    output logic [XLEN-1 : 0] inst, // to IFU

    AXI4.Master               bus  // from/to AXI4 MEM
);
    localparam OFFSET_BITS = $clog2(BYTES);
    localparam INDEX_BITS = $clog2(CNT);
    localparam TAG_BITS = XLEN - OFFSET_BITS - INDEX_BITS;

    typedef struct packed {
        logic                   valid;
        logic [TAG_BITS-1 : 0]  tag;
        logic [BYTES*8-1 : 0]   data;
    } icache_entry;

    icache_entry cache [0: CNT-1];

    logic [TAG_BITS-1 : 0]    tag_r, tag;
    logic [INDEX_BITS-1 : 0]  idx, idx_r;
    logic [OFFSET_BITS-1 : 0] offset, offset_r;
    logic [XLEN-1 : 0]        inst_r;
    logic [XLEN-1 : 0]        addr_r;
    logic [XLEN-1 : 0]        cache_data_r;
    logic                     hit_r;
    logic                     cacheable;

    assign {tag_r, idx_r, offset_r} = addr_r; // 直接映射
    assign {tag, idx, offset} = addr;
    assign cacheable = (addr[31:28] == 4'd2) | (addr[31:28] == 4'd3);  // 仅MROM和Flash才可被Icache缓存

    enum logic [2:0] {IDLE, LOOKUP, AXI_REQ, AXI_RESP, RESP} current, next;

    always_comb begin
        next = current;
        unique case (current)
            IDLE: begin
                if (addr_valid && cache_ready) next = cacheable ? LOOKUP : AXI_REQ;
            end
            LOOKUP: begin
                if (hit_r) next = RESP;
                else     next = AXI_REQ;
            end
            AXI_REQ: begin
                if (bus.ARvalid && bus.ARready) next = AXI_RESP;
            end
            AXI_RESP: begin
                if (bus.Rvalid && bus.Rready) next = RESP;
            end
            RESP: begin
                if (inst_ready) next = IDLE;
            end
            default: next = IDLE;
        endcase
    end


    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            current <= IDLE;
            hit_r  <= 1'b0;
            for (int i = 0; i < CNT; i++) begin
                cache[i].valid <= 1'b0;
            end
        end 
        else begin
            current <= next;
            unique case (current)
                IDLE: begin
                    if (addr_valid && cache_ready) begin
                        addr_r <= addr;
                        if(cacheable) begin
                            hit_r  <= cache[idx].valid && (cache[idx].tag == tag);
                            cache_data_r <= cache[idx].data;
                        end
                    end
                end
                LOOKUP: begin
                    if(hit_r)
                        inst_r <= cache_data_r;
                end
                AXI_REQ: begin

                end
                AXI_RESP : begin
                    if (bus.Rvalid && bus.Rready) begin
                        cache[idx_r].valid <= 1'b1;
                        cache[idx_r].tag   <= tag_r;
                        cache[idx_r].data  <= bus.Rdata;
                        inst_r <= bus.Rdata;
                    end
                end
                RESP: begin
                    
                end
                default: ;
            endcase
        end
    end


    assign cache_ready = (current == IDLE);
    assign inst_valid = (current == RESP);
    assign inst = inst_r;

    // 单拍取指：len=0, size=word, burst=INCR
    assign bus.ARaddr  = addr_r;
    assign bus.ARvalid = (current == AXI_REQ);
    assign bus.ARid    = '0;
    assign bus.ARlen   = '0;
    assign bus.ARsize  = 3'b010;
    assign bus.ARburst = 2'b01;
    assign bus.Rready  = current == AXI_RESP;

    // Icache只读不涉及任何写通道信号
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
endmodule
