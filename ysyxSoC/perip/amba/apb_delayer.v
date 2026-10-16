module apb_delayer(
  input         clock,
  input         reset,
  input  [31:0] in_paddr,
  input         in_psel,
  input         in_penable,
  input  [2:0]  in_pprot,
  input         in_pwrite,
  input  [31:0] in_pwdata,
  input  [3:0]  in_pstrb,
  output        in_pready,
  output [31:0] in_prdata,
  output        in_pslverr,

  output [31:0] out_paddr,
  output        out_psel,
  output        out_penable,
  output [2:0]  out_pprot,
  output        out_pwrite,
  output [31:0] out_pwdata,
  output [3:0]  out_pstrb,
  input         out_pready,
  input  [31:0] out_prdata,
  input         out_pslverr
);

  localparam RATIO = 3; // 主频与APB外设频率的比值，假设外设100MHz,主频是300MHz,硬编码暂定为3
  localparam SCALE = 128; // delay_cnt的缩放系数，用于减少RATIO小数部分的精度损失
  localparam STEP = RATIO * SCALE;  // acc计数步长
  localparam IDLE = 2'b00, WAIT_READY = 2'b01, DELAY = 2'b10;
  reg [1:0] state, next;
  reg [31:0] in_prdata_r, delay_cnt, acc;
  reg in_pslverr_r;
  wire req_phase; // 允许向从设备透传请求的阶段

  always @(*) begin
    case(state)
      IDLE: begin
        if (in_psel && in_penable) next = WAIT_READY;
      end
      WAIT_READY: begin
        if (out_pready) next = DELAY;
      end
      DELAY: begin
        if (delay_cnt <= 0) next = IDLE;
      end
      default: next = IDLE;
    endcase
  end

  always @(posedge clock) begin
    if (reset) begin
      state <= IDLE;
      delay_cnt <= 0;
      in_prdata_r <= 0;
      in_pslverr_r <= 0;
      acc <= 0;
    end else begin
      state <= next;
      if(state == WAIT_READY) begin
        if(out_pready) begin
          in_prdata_r <= out_prdata;
          in_pslverr_r <= out_pslverr;
          acc <= 0;
          delay_cnt <= (acc + STEP) / SCALE; // SCALE必须设置为2的幂次方避免除法。
        end
        else begin
          acc <= acc + STEP;
        end
      end
      if (state == DELAY)
        delay_cnt <= (delay_cnt > 0) ? delay_cnt-1 : 0;
      if (state == IDLE) begin
        delay_cnt <= 0;
      end
    end
  end

  // 请求直通：仅在 IDLE/WAIT_READY 阶段向从设备透传；进入 DELAY（应答已收到，正在向上游延迟应答）
  // 后必须撤销 psel/penable——APB 要求 master 在 pready 后一拍结束本次传输，若继续保持，
  // 从设备（如 spi XIP 控制器）会误判为又发起一次访问，导致回读到上一笔地址的数据。
  assign req_phase   = state != DELAY;
  assign out_paddr   = in_paddr;
  assign out_psel    = in_psel    && req_phase;
  assign out_penable = in_penable && req_phase;
  assign out_pprot   = in_pprot;
  assign out_pwrite  = in_pwrite;
  assign out_pwdata  = in_pwdata;
  assign out_pstrb   = in_pstrb;

  // 应答延迟
  assign in_pready   = (delay_cnt <= 0) && (state == DELAY); 
  assign in_prdata   = in_prdata_r;
  assign in_pslverr  = in_pslverr_r;

endmodule
