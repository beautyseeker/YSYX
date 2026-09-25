package defs_pkg;
    // 1. 先定义基础枚举类型
    typedef enum logic [3:0] {
        ALU_ADD    = 4'b0000,
        ALU_SUB    = 4'b1000,
        ALU_SLL    = 4'b0001,
        ALU_SLT    = 4'b0010,
        ALU_SLTU   = 4'b0011,
        ALU_XOR    = 4'b0100,
        ALU_SRL    = 4'b0101,
        ALU_SRA    = 4'b1101,
        ALU_OR     = 4'b0110,
        ALU_AND    = 4'b0111,
        ALU_COPY_B = 4'b1111 
    } alu_op_t;

    typedef enum logic[1:0] {
        B_SRC_REG = 2'b00,
        B_SRC_IMM = 2'b01,
        B_SRC_PC  = 2'b10
    } ALU_b_src_sel_e;

    typedef enum logic [1:0] {
        A_SRC_REG = 2'b00,
        A_SRC_IMM = 2'b01,
        A_SRC_PC  = 2'b10
    } ALU_a_src_sel_e;

    typedef enum logic {
        MEM_SIGNED   = 1'b1,
        MEM_UNSIGNED = 1'b0
    } mem_sign_e;

    typedef enum logic [1:0] {
        MEM_BYTE     = 2'b00,
        MEM_HALF     = 2'b01,
        MEM_WORD     = 2'b10
    } mem_size_e;

    typedef enum logic [1:0] { 
        ALU_RES = 2'b00,
        MEM_LOAD = 2'b01,
        PC_INC = 2'b10,
        CSR = 2'b11
     } WB_sel_e;

    typedef enum logic [2:0] {
        PC_PLUS4  = 3'b000,
        PC_BRANCH = 3'b001,
        PC_JMP   = 3'b010,
        PC_TRAP_ENT = 3'b011,
        PC_TRAP_RET = 3'b100,
        PC_DEBUG = 3'b101,
        PC_VECTOR = 3'b110
    } PC_sel_e;

    typedef enum logic [31:0] { 
        EXC_INST_MISALIGNED = 32'd0,
        EXC_INST_FAULT      = 32'd1,
        EXC_ILLEGAL_INST    = 32'd2,
        EXC_BREAKPOINT      = 32'd3,
        EXC_ACCESS_MISALIGNED = 32'd4,
        EXC_ACCESS_OUT_OF_RANGE = 32'd5,
        EXC_STORE_MISALIGNED = 32'd6,
        EXC_STORE_OUT_OF_RANGE = 32'd7,
        EXC_ECALL_U         = 32'd8,
        EXC_ECALL_S         = 32'd9,
        EXC_ECALL_M         = 32'd11,
        EXC_INST_PAGE_FAULT     = 32'd12,
        EXC_LOAD_PAGE_FAULT     = 32'd13,
        EXC_STORE_PAGE_FAULT    = 32'd15,
        EXC_NONE            = 32'd16,  // 自定义：无异常

        EXC_S_SOFT_INT = 32'h80000001,
        EXC_M_SOFT_INT = 32'h80000003,
        EXC_S_TIMER_INT = 32'h80000005,
        EXC_M_TIMER_INT = 32'h80000007,
        EXC_S_EXT_INT = 32'h80000009,
        EXC_M_EXT_INT = 32'h8000000B
    } EXCPT_CAUSE;

    // 2. 最后定义引用了上述类型的结构体
    typedef struct packed {
        alu_op_t        ALU_op;      
        logic           reg_write_en;
        logic           mem_read_en; 
        logic           mem_write_en;
        WB_sel_e        WB_sel;
        logic           jmp_en;   
        PC_sel_e        PC_sel; 
        ALU_a_src_sel_e   ALU_a_src_sel;     
        ALU_b_src_sel_e   ALU_b_src_sel;
        mem_sign_e      mem_sign;
        mem_size_e      mem_size;

        EXCPT_CAUSE     EXCPT_code;
    } Ctrl_sig_t; 

    typedef struct packed {
        logic [31:0] CSR_tvec;
        logic [31:0] CSR_epc;
        logic [31:0] CSR_mstatus;
        logic [31:0] CSR_mcause;
        logic [63:0] CSR_mcycle;
        logic [31:0] CSR_mvendorid;
        logic [31:0] CSR_marchid;
    } CSR_bundle_out;

`ifdef PERF
`ifdef VERILATOR
    // 性能计数器按访问地址归类的存储区域，与所在平台（Makefile PLATFORM）的地址空间一致
`ifdef PERF_SOC
    localparam int PERF_NR_REGION = 8;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_SRAM, RG_MROM, RG_FLASH, RG_PSRAM, RG_SDRAM, RG_CLINT, RG_MMIO, RG_OTHER
    } perf_region_e;

    function automatic perf_region_e perf_region(input logic [31:0] addr);
        // CLINT 落在 UART 的 4KB 窗口内，必须先于 MMIO 判断
        if      (addr inside {[32'h0f00_0000 : 32'h0f00_1fff]}) return RG_SRAM;
        else if (addr inside {[32'h2000_0000 : 32'h2000_0fff]}) return RG_MROM;
        else if (addr inside {[32'h3000_0000 : 32'h3fff_ffff]}) return RG_FLASH;
        else if (addr inside {[32'h8000_0000 : 32'h803f_ffff]}) return RG_PSRAM;
        else if (addr inside {[32'ha000_0000 : 32'ha7ff_ffff]}) return RG_SDRAM;
        else if (addr inside {[32'h1000_0048 : 32'h1000_004f]}) return RG_CLINT;
        else if (addr inside {[32'h1000_0000 : 32'h1001_1fff],
                              [32'h2100_0000 : 32'h211f_ffff]}) return RG_MMIO;
        else return RG_OTHER;
    endfunction
`else
    // NPC 仿真壳：Xbar 只挂 PMEM 与 UART，CLINT 在核内
    localparam int PERF_NR_REGION = 4;
    typedef enum logic [$clog2(PERF_NR_REGION)-1:0] {
        RG_PMEM, RG_UART, RG_CLINT, RG_OTHER
    } perf_region_e;

    function automatic perf_region_e perf_region(input logic [31:0] addr);
        if      (addr inside {[32'h8000_0000 : 32'h87ff_ffff]}) return RG_PMEM;
        else if (addr inside {[32'h1000_0048 : 32'h1000_004f]}) return RG_CLINT;
        else if (addr inside {[32'h1000_0000 : 32'h1000_0004]}) return RG_UART;
        else return RG_OTHER;
    endfunction
`endif
`endif
`endif

    // 添加默认内存初始化文件路径
    parameter string RAM_FILE_DEFAULT = "/home/passion/ysyx-workbench/am-kernels/tests/cpu-tests/build/fib-minirv-npc.hex";
    parameter string ROM_FILE_DEFAULT = "/home/passion/ysyx-workbench/am-kernels/tests/cpu-tests/build/fib-minirv-npc.hex";
    function automatic string get_init_file(string arg_name, string default_val);
        string file_path;
        string plus_arg_fmt;
        
        file_path = default_val;
        
        // 构造格式字符串，例如 "ram_file=%s"
        plus_arg_fmt = {arg_name, "=%s"};

        // 尝试获取命令行参数
        if ($value$plusargs(plus_arg_fmt, file_path)) begin
            $display("Init: Loading %s from command line: %s", arg_name, file_path);
        end else begin
            $display("Init: Loading %s from default: %s", arg_name, file_path);
        end

        return file_path;
    endfunction
endpackage
