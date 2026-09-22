module vga_top_apb(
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

  output [7:0]  vga_r,
  output [7:0]  vga_g,
  output [7:0]  vga_b,
  output        vga_hsync,
  output        vga_vsync,
  output        vga_valid
);

localparam    H_FRONTPORCH = 96;
localparam    H_ACTIVE     = 144;
localparam    H_BACKPORCH  = 784;
localparam    H_TOTAL      = 800;

localparam    V_FRONTPORCH = 2;
localparam    V_ACTIVE     = 35;
localparam    V_BACKPORCH  = 515;
localparam    V_TOTAL      = 525;

localparam    FB_WIDTH     = 640;
localparam    FB_HEIGHT    = 480;

  //像素计数值
  reg [23:0]   fb[0:(FB_WIDTH*FB_HEIGHT-1)];
  wire [23:0]  pixel_data;
  reg [9:0]    x_cnt;
  reg [9:0]    y_cnt;
  wire         h_valid;
  wire         v_valid;
  wire [9:0]   x;
  wire [9:0]   y;

  wire reset_n = ~reset;
  wire pclk = clock;
  wire [18:0] fb_word_idx = in_paddr[20:2];

  always @(posedge pclk) begin
    if (in_psel && in_penable && in_pwrite) begin
        if(in_pstrb[0]) fb[fb_word_idx][7:0] <= in_pwdata[7:0];
        if(in_pstrb[1]) fb[fb_word_idx][15:8] <= in_pwdata[15:8];
        if(in_pstrb[2]) fb[fb_word_idx][23:16] <= in_pwdata[23:16];
      end
  end

  always @(negedge reset_n or posedge pclk) //行像素计数
  if (reset_n == 1'b0)
    x_cnt <= 1;
  else
  begin
    if (x_cnt == H_TOTAL)
        x_cnt <= 1;
    else
        x_cnt <= x_cnt + 10'd1;
  end

  always @(posedge pclk)  //列像素计数
    if (reset_n == 1'b0)
        y_cnt <= 1;
    else
    begin
        if (y_cnt == V_TOTAL & x_cnt == H_TOTAL)
            y_cnt <= 1;
        else if (x_cnt == H_TOTAL)
            y_cnt <= y_cnt + 10'd1;
    end
  //生成同步信号
  assign vga_hsync = (x_cnt > H_FRONTPORCH);
  assign vga_vsync = (y_cnt > V_FRONTPORCH);
  //生成消隐信号
  assign h_valid = (x_cnt > H_ACTIVE) & (x_cnt <= H_BACKPORCH);
  assign v_valid = (y_cnt > V_ACTIVE) & (y_cnt <= V_BACKPORCH);
  assign vga_valid = h_valid & v_valid;
  //计算当前有效像素坐标
  assign x = h_valid ? (x_cnt - (H_ACTIVE+1)) : {10{1'b0}};
  assign y = v_valid ? (y_cnt - (V_ACTIVE+1)) : {10{1'b0}};
  //设置像素颜色值
  assign pixel_data = fb[y*FB_WIDTH + x];
  assign {vga_r, vga_g, vga_b} =  pixel_data;

  //设置返回数据
  assign in_prdata = {8'b0, fb[fb_word_idx]};
  assign in_pready = 1'b1;
  assign in_pslverr = 1'b0;

endmodule
