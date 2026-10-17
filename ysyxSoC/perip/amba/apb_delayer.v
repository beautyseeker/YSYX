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
  localparam  WAIT_READY = 2'b01, DELAY = 2'b10;
  reg [1:0] state, next;
  reg [31:0] in_prdata_r, delay_cnt, acc;
  reg in_pslverr_r;
  wire req_phase; // 允许向从设备透传请求的阶段
  // 从设备当拍给出应答：APB 的 ACCESS 相位必须是 psel&penable 同拍，只有同拍应答的数据才可信
  wire slave_resp = out_psel && out_penable && out_pready;

  always @(*) begin
    case(state)
      WAIT_READY: begin
        if (in_psel && in_penable && slave_resp) next = DELAY;
      end
      DELAY: begin
        if (delay_cnt <= 0) next = WAIT_READY;
      end
      default: next = WAIT_READY;
    endcase
  end

    always_ff @(posedge clock) begin
        if (reset) begin
            state      <= WAIT_READY;
            acc        <= '0;
            delay_cnt  <= '0;
            in_prdata_r   <= '0;
            in_pslverr_r  <= '0;
        end else begin
          state <= next;
            case (state)
                WAIT_READY: begin
                    if (in_psel && in_penable && slave_resp) begin
                        // 从设备应答，锁存从机应答，进入 DELAY
                        in_prdata_r  <= out_prdata;
                        in_pslverr_r <= out_pslverr;
                        delay_cnt <= (acc + STEP) >> 7;   // SCALE = 128 = 2^7
                        acc       <= '0;
                    end else if (in_psel && in_penable) begin
                        // 请求已发出但从设备未应答：累加等待时间
                        acc <= acc + STEP;
                    end
                end
                DELAY: begin
                    delay_cnt <= (delay_cnt > 0) ? delay_cnt - 1 : 0;
                end
                default: begin
                    state <= WAIT_READY;
                end
            endcase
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
