// =============================================================================
// perf_ctr.sv —— 计数原语：加一个计数器 = 一行实例化
// =============================================================================
module perf_ctr #(parameter int W = 64) (
    input  logic         clk,
    input  logic         rst_n,
    input  logic         inc,
    output logic [W-1:0] val
);
`ifdef PERF
`ifdef VERILATOR
    logic [W-1:0] v;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) v <= '0; else if (inc) v <= v + 1'b1;
    assign val = v;
`else
    assign val = '0;
`endif
`else
    assign val = '0;
`endif
endmodule
