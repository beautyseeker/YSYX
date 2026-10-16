// REG_ADDR_WIDTH 必须在参数列表里声明：端口用了它，SV 参数前向引用 yosys 内建前端读不进
module RegisterFile #(REG_COUNT = 32, DATA_WIDTH = 32, REG_ADDR_WIDTH = $clog2(REG_COUNT))
(
    input logic                         clk,
    input logic                         rst_n,
    input logic [REG_ADDR_WIDTH-1:0]  rs1_addr,
    input logic [REG_ADDR_WIDTH-1:0]  rs2_addr,
    input logic [REG_ADDR_WIDTH-1:0]  rd_addr,
    input logic [DATA_WIDTH-1:0]      write_data,
    input logic                       reg_write_en,

    output logic [DATA_WIDTH-1:0] rs1_data,
    output logic [DATA_WIDTH-1:0] rs2_data
);

    logic [DATA_WIDTH-1:0] gpr [REG_COUNT-1:0]/* verilator public_flat_rd */; 
    // Read operation (combinational)
    assign rs1_data = (rs1_addr == 0) ? 0 : gpr[rs1_addr]; // x0 is always zero
    assign rs2_data = (rs2_addr == 0) ? 0 : gpr[rs2_addr]; // x0 is always zero

    // Write operation (synchronous)
    always_ff @(posedge clk) begin
        if (!rst_n) begin
            integer i;
            for (i = 0; i < REG_COUNT; i++) begin
                gpr[i] <= {DATA_WIDTH{1'b0}};
            end
        end else if (reg_write_en && rd_addr != 0) begin  // x0寄存器禁止写入
            gpr[rd_addr] <= write_data;
        end
    end

endmodule
