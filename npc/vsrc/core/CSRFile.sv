import defs_pkg::*;

module CSRFile #(parameter XLEN=32)
(
    input logic clk,
    input logic rst_n,
    input defs_pkg::Ctrl_sig_t ctrl_sig,     // 端口类型必须全限定, 见 yosys-sta/fmax/README.md §前提3
    input logic [XLEN-1:0] csr_instruction,
    input logic [XLEN-1:0] CSR_RS1,
    input logic [XLEN-1:0] CSR_imm,
    input logic [XLEN-1:0] PC_current,

    output logic [XLEN-1:0] csr_read_out,
    output defs_pkg::CSR_bundle_out csr_bundle_out
);
    // 定义一些常用CSR寄存器地址
    localparam CSR_MCYCLE = 12'hB00; // 机器周期计数器（只读）
    localparam CSR_MCYCLEH = 12'hB80; // 机器周期计数器高位（只读）
    localparam CSR_MSTATUS = 12'h300;
    localparam CSR_MTVEC   = 12'h305;
    localparam CSR_MEPC    = 12'h341;
    localparam CSR_MCAUSE  = 12'h342;
    localparam CSR_MVENDORID = 12'hF11; // 供应商ID（只读，返回0）
    localparam CSR_MARCHID   = 12'hF12; // 体系结构ID（只读，返回0）

    // 定义CSR寄存器
    logic [XLEN-1:0] mstatus, mtvec, mepc, mcause, mcycle, mcycleh, mvendorid, marchid;

     // 供应商ID和体系结构ID固定为0，表示这是一个简单的实现
    assign mvendorid = 32'h79737978;  // ysyx的ASCII码
    assign marchid = 32'd26020061;   // 一生一芯学号

    logic [XLEN-1:0] CSR_new;
    logic [XLEN-1:0] CSR_old; 
    logic [11:0] csr_addr;
    logic [2:0] CSR_op;
    logic csr_write_en;

    assign CSR_op = csr_instruction[14:12];
    assign csr_addr = csr_instruction[31:20];
    assign CSR_old = csr_read_out;
    assign csr_write_en = (ctrl_sig.WB_sel == CSR && ctrl_sig.reg_write_en);

    always_comb begin : CSR_ALU
        case(CSR_op)
            3'b001: CSR_new = CSR_RS1; // CSRRW
            3'b010: CSR_new = CSR_old | CSR_RS1; // CSRRS
            3'b011: CSR_new = CSR_old & ~CSR_RS1; // CSRRC
            3'b101: CSR_new = CSR_imm; // CSRRWI
            3'b110: CSR_new = CSR_old | CSR_imm; // CSRRSI
            3'b111: CSR_new = CSR_old & ~CSR_imm; // CSRRCI
            default: CSR_new = 'x;
        endcase
    end

    // CSR寄存器值无条件异步读出
    always_comb begin : CSR_read
        case (csr_addr)
            CSR_MCYCLE:    csr_read_out = mcycle;
            CSR_MCYCLEH:   csr_read_out = mcycleh;
            CSR_MSTATUS:   csr_read_out = mstatus;
            CSR_MTVEC:     csr_read_out = mtvec;
            CSR_MEPC:      csr_read_out = mepc;
            CSR_MCAUSE:    csr_read_out = mcause;
            CSR_MARCHID:   csr_read_out = marchid;
            CSR_MVENDORID: csr_read_out = mvendorid;
            default:       csr_read_out = 'x; // 不应该发生
        endcase
    end

    // 逐字段赋给端口成员（不用 '{...} 赋值模式: yosys 不支持）
    assign csr_bundle_out.CSR_tvec      = mtvec;
    assign csr_bundle_out.CSR_epc       = mepc;
    assign csr_bundle_out.CSR_mstatus   = mstatus;
    assign csr_bundle_out.CSR_mcause    = mcause;
    assign csr_bundle_out.CSR_mcycle    = {mcycleh, mcycle};
    assign csr_bundle_out.CSR_mvendorid = mvendorid;
    assign csr_bundle_out.CSR_marchid   = marchid;

    // CSR写操作（时序逻辑）
    always_ff @(posedge clk or negedge rst_n) begin : CSR_write
        if (!rst_n) begin
            mstatus  <= '0;
            mtvec    <= '0;
            mepc     <= '0;
            mcause   <= '0;
            mcycle   <= '0;
            mcycleh  <= '0;
        end
        else begin
            {mcycleh, mcycle} <= {mcycleh, mcycle} + 1; // 64位周期计数器
            if(ctrl_sig.PC_sel == PC_TRAP_ENT) begin : internal_trap
                mepc <= PC_current; // 保存异常发生时的PC
                mcause <= ctrl_sig.EXCPT_code; // 保存异常原因
                mstatus <= mstatus & ~32'h8; // 设置MIE位为0关闭中断，屏蔽后续非高优先级中断
                // dump_all();
                // $display("hard trap occurred at PC=0x%08h with cause=0x%08h\n", PC_current, EXCPT_code);
            end 
            else if (ctrl_sig.PC_sel == PC_TRAP_RET) begin
                mstatus <= mstatus | 32'h8; // 恢复MIE位开中断，返回正常执行
            end
            else if (csr_write_en) begin : CSR_inst_write
                case (csr_addr)
                    CSR_MSTATUS: mstatus <= CSR_new;
                    CSR_MTVEC:   mtvec   <= CSR_new;
                    CSR_MEPC:    mepc    <= CSR_new;
                    CSR_MCAUSE:  mcause  <= CSR_new;
                    default: /* 不应该发生，忽略写入 */ ;
                endcase
                // dump_all();
                // $display("CSR write: addr=0x%03h data=0x%08h\n", csr_addr, CSR_new);    
            end
        end 
    end

endmodule
