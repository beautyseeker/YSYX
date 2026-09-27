// =============================================================================
// dut_hooks.cpp —— DutHooks 钩子表的存储（core 侧）
// -----------------------------------------------------------------------------
// 为什么需要这张表（README §1 症状 3）：DPI 符号是 extern "C"、**链接期**按名字绑定，
// 无法在运行期换成不同实现；而它们的函数体过去直接摸 Simlator::instance，导致
// 「平台/内存层反向依赖引擎」，没法单独测试。现在函数体只做转投：
//   引擎装配时 dut_hooks_install(...) 装表（src/NPC.cpp 的构造/析构），
//   板级/内存层用 dut_hooks() 取表调用。
// 没有钩子时各函数指针为 nullptr，调用方必须先判空（见 src/memory/pmem.cpp 的 DPI 外壳）。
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
