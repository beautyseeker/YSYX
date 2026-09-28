// =============================================================================
// dut_hooks.cpp —— DutHooks 钩子表的存储（core 侧）
// =============================================================================
#include "core/IDut.hpp"

namespace {
// 默认构造即全 nullptr（DutHooks 的成员默认值）= 「未安装」
DutHooks g_hooks;
}  // namespace

void dut_hooks_install(const DutHooks &hooks) {
    g_hooks = hooks;
}

const DutHooks &dut_hooks() {
    return g_hooks;
}
