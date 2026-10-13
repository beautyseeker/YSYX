#include "dut_top.h"        // 只为打印顶层名（DUT_TOP_TOSTRING(TOP_NAME)）
#include "Simlator.hpp"

void init_monitor(int argc, char *argv[]);

int main(int argc, char **argv) {
    Simlator sim(dut_create(argc, argv));
    sim.init(argc, argv);
    printf("%s initialized in SimEnv.\n", DUT_TOP_TOSTRING(TOP_NAME));
    init_monitor(argc, argv);
    sim.perf_report();
    return sim.perf_exit_code();   // P1.4：默认 0；PERF_CHECK_EXIT=1 且恒等式失败时为 1
}
