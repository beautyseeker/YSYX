module IMMU(
    input                     clk,
    input                     rst_n,

    // from IFU
    input                     ifu_valid,
    input [31:0]              vaddr,
    input [31:0]              satp,
    input                     acces_type,
    input                     prio_mode,
    output                    mmu_ready,

    // to IFU
    output                    paddr_valid,
    output [31:0]             paddr,
    output                    page_fault,
    input                     ifu_ready,

    // From/to AXI4 MEM
    output AXI4.Master        bus
);

endmodule
