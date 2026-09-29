#pragma once
// DUT 侧通知：下一次退休不要让参考模型执行，改为采纳 DUT 的寄存器。
// SIM_DIFFTEST=0 时是空函数，RTL 的 DPI 可以无条件调用。
#ifdef __cplusplus
extern "C" {
#endif
void difftest_skip_ref(void);
#ifdef __cplusplus
}
#endif
