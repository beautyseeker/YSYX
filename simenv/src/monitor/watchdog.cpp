// =============================================================================
// watchdog.cpp —— 看门狗观察者（S3：从 execute() 的每拍判定迁出，见 README §3.3/§6）
// -----------------------------------------------------------------------------
// S3 前：execute() 每拍自己维护 idle_cycles、判两个阈值，命中就调 print_watchdog_state()。
// S3 后：整块逻辑搬到这里；阈值仍来自运行期配置（Config 的 stall_max() / cycle_max()，
// 由 STALL=n / CYCLES=n 解析），报告仍是 monitor.cpp 的 print_watchdog_state()（同一层：它
// 要打寄存器快照，并让各功能 dump 诊断信息——ITRACE 的指令环走 on_report()）。
//
// 两个阈值（语义与 S3 前逐字一致）：
//   1) 连续 stall_max 拍没有指令退休：核内状态机卡死、总线无响应，或非法指令空转
//   2) 总周期数超过 cycle_max（可选，CYCLES=n）：还在退休指令但已经跑飞（如死循环）
// 任一命中即打印诊断信息并以非 0 退出（print_watchdog_state 内部 exit(-1)）。
//
// 为什么它是"每拍"观察者（on_cycle）而不是"提交"观察者（on_commit）：1) 的判据就是
// "连续多少拍没有提交"，只在提交拍被调用等于永远看不到卡死。
// =============================================================================
#include "core/Observer.hpp"
#include "Simlator.hpp"
#include "monitor.h"

namespace {

class WatchdogObserver : public CommitObserver {
public:
    explicit WatchdogObserver(Simlator &cpu) : cpu(cpu) {}

    // 复位 = 重新开始："连续无退休拍数"随之归零（S3 前是 Simlator::reset() 里显式清零）
    void on_reset() override { idle_cycles = 0; }

    void on_cycle(const CoreSnapshot &before, const CoreSnapshot &after) override {
        (void)after;  // 报告里的 PC 由 print_watchdog_state() 经 cpu.get_pc() 取（= 沿后 PC）
        const bool retire = !before.in_reset && before.fire;
        idle_cycles = retire ? 0 : idle_cycles + 1;

        const RunConfig &cfg = cpu.get_config();
        char reason[128];
        const char *hit = nullptr;
        if (cfg.stall_max() != 0 && idle_cycles >= cfg.stall_max()) {
            snprintf(reason, sizeof(reason), "no instruction committed in the last %lu cycles", idle_cycles);
            hit = reason;
        } else if (cfg.cycle_max() != 0 && cpu.get_statistic().cycle_nr >= (uint64_t)cfg.cycle_max()) {
            snprintf(reason, sizeof(reason), "cycle budget CYCLES=%d exceeded", cfg.cycle_max());
            hit = reason;
        }
        if (hit != nullptr) {
            trace_event(&cpu, (uint32_t)cpu.get_pc(), (uint32_t)cpu.get_inst(),
                        "watchdog: %s", hit);
            print_watchdog_state(&cpu, hit);  // 打印诊断信息后退出，不再返回
        }
    }

private:
    Simlator &cpu;
    uint64_t idle_cycles = 0;  // 距上一次指令退休已经过去的周期数
};

}  // namespace

std::unique_ptr<CommitObserver> make_watchdog_observer(Simlator &cpu) {
    // 无编译期开关：是否生效由运行期阈值（stall_max / cycle_max）决定
    return std::unique_ptr<CommitObserver>(new WatchdogObserver(cpu));
}
