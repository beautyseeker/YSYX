#include "dut_top.h"        // 只为打印顶层名（DUT_TOP_TOSTRING(TOP_NAME)）
#include "Simlator.hpp"

void init_monitor(int argc, char *argv[]);

int main(int argc, char **argv) {
    // 装配点：这里知道"选哪个平台"（其余平台细节都在 src/platform/<平台>.cpp 适配器里）。
    // Verilated::commandArgs() 也由适配器负责调用。DUT 的所有权（S4）随 unique_ptr 转给引擎。
    Simlator sim(dut_create(argc, argv));
    sim.init(argc, argv);
    printf("%s initialized.\n", DUT_TOP_TOSTRING(TOP_NAME));
    init_monitor(argc, argv);
    sim.perf_report();
    return 0;
}
