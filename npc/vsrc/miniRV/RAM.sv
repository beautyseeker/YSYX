import "DPI-C" function int  npc_pmem_read(input int raddr);
import "DPI-C" function void npc_pmem_write(input int waddr, input int wdata, input byte wmask);

// NPC 平台主存：存储本体在 C++ pmem，按字对齐访问
// 延迟 = AR/AW(+W) 握手之后、R/B valid 之前额外等待的周期数，运行时 +mem_latency=N 指定
module RAM #(parameter XLEN = 32) (
    input logic clk,
    input logic rst_n,
    AXI4.Slave bus
);

    int unsigned latency;
    initial begin
        if (!$value$plusargs("mem_latency=%d", latency)) latency = 0;
        $display("[RAM] extra latency = %0d cycle(s)", latency);
    end

    // ---------- 读通道 ----------
    enum logic [1:0] {RD_IDLE, RD_WAIT, RD_RESP} rd_cur;
    logic [31:0] rd_addr, rd_data;
    logic [3:0]  rd_id;
    int unsigned rd_cnt;

    assign bus.ARready = rd_cur == RD_IDLE;
    assign bus.Rvalid  = rd_cur == RD_RESP;
    assign bus.Rdata   = rd_data;
    assign bus.Rid     = rd_id;
    assign bus.Rresp   = 2'b00;
    assign bus.Rlast   = 1'b1;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            rd_cur <= RD_IDLE;
        end else begin
            unique case (rd_cur)
                RD_IDLE: if (bus.ARvalid) begin
                    rd_addr <= bus.ARaddr;
                    rd_id   <= bus.ARid;
                    if (latency == 0) begin
                        rd_data <= npc_pmem_read(bus.ARaddr);
                        rd_cur  <= RD_RESP;
                    end else begin
                        rd_cnt <= latency - 1;
                        rd_cur <= RD_WAIT;
                    end
                end
                RD_WAIT: begin
                    if (rd_cnt == 0) begin
                        rd_data <= npc_pmem_read(rd_addr);
                        rd_cur  <= RD_RESP;
                    end else begin
                        rd_cnt <= rd_cnt - 1;
                    end
                end
                RD_RESP: if (bus.Rready) rd_cur <= RD_IDLE;
                default: rd_cur <= RD_IDLE;
            endcase
        end
    end

    // ---------- 写通道：AW 与 W 可任意先后到达 ----------
    enum logic [1:0] {WR_IDLE, WR_WAIT, WR_RESP} wr_cur;
    logic        aw_got, w_got;
    logic [31:0] wr_addr, wr_data;
    logic [3:0]  wr_strb, wr_id;
    int unsigned wr_cnt;

    logic aw_hs, w_hs;
    assign bus.AWready = wr_cur == WR_IDLE && !aw_got;
    assign bus.Wready  = wr_cur == WR_IDLE && !w_got;
    assign aw_hs = bus.AWvalid && bus.AWready;
    assign w_hs  = bus.Wvalid  && bus.Wready;

    logic [31:0] cur_waddr, cur_wdata;
    logic [3:0]  cur_wstrb;
    assign cur_waddr = aw_got ? wr_addr : bus.AWaddr;
    assign cur_wdata = w_got  ? wr_data : bus.Wdata;
    assign cur_wstrb = w_got  ? wr_strb : bus.Wstrb;

    assign bus.Bvalid = wr_cur == WR_RESP;
    assign bus.Bid    = wr_id;
    assign bus.Bresp  = 2'b00;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            wr_cur <= WR_IDLE;
            aw_got <= 1'b0;
            w_got  <= 1'b0;
        end else begin
            unique case (wr_cur)
                WR_IDLE: begin
                    if (aw_hs) begin
                        wr_addr <= bus.AWaddr;
                        wr_id   <= bus.AWid;
                        aw_got  <= 1'b1;
                    end
                    if (w_hs) begin
                        wr_data <= bus.Wdata;
                        wr_strb <= bus.Wstrb;
                        w_got   <= 1'b1;
                    end
                    if ((aw_got || aw_hs) && (w_got || w_hs)) begin
                        aw_got <= 1'b0;
                        w_got  <= 1'b0;
                        if (latency == 0) begin
                            npc_pmem_write(cur_waddr, cur_wdata, {4'b0, cur_wstrb});
                            wr_cur <= WR_RESP;
                        end else begin
                            wr_addr <= cur_waddr;
                            wr_data <= cur_wdata;
                            wr_strb <= cur_wstrb;
                            wr_cnt  <= latency - 1;
                            wr_cur  <= WR_WAIT;
                        end
                    end
                end
                WR_WAIT: begin
                    if (wr_cnt == 0) begin
                        npc_pmem_write(wr_addr, wr_data, {4'b0, wr_strb});
                        wr_cur <= WR_RESP;
                    end else begin
                        wr_cnt <= wr_cnt - 1;
                    end
                end
                WR_RESP: if (bus.Bready) wr_cur <= WR_IDLE;
                default: wr_cur <= WR_IDLE;
            endcase
        end
    end

endmodule
