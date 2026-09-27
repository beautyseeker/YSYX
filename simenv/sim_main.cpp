#include "dut_top.h"        // 只为打印顶层名（DUT_TOP_TOSTRING(TOP_NAME)）
#include "Simlator.hpp"

void init_monitor(int argc, char *argv[]);

int main(int argc, char **argv) {
    // 装配点：这里知道"选哪个平台"（其余平台细节都在 src/platform/<平台>.cpp 适配器里）。
    // Verilated::commandArgs() 也由适配器负责调用。
    IDut* dut = dut_create(argc, argv);
    auto cpu = Simlator(dut);
    cpu.init(argc, argv);
    printf("%s initialized.\n", DUT_TOP_TOSTRING(TOP_NAME));
    init_monitor(argc, argv);
    cpu.perf_report();
    printf("monitor initialized.\n");
    printf("Should not reach here.\n");
    return 0;
}
