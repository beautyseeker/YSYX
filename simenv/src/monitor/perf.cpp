// =============================================================================
// perf.cpp —— 提交级性能派生观察者（P1.3 提交级口径 / P2.1 ROI 快照）
// =============================================================================
#include "core/Observer.hpp"
#include "Simlator.hpp"

#if SIM_PERF

namespace {

class PerfObserver : public CommitObserver {
public:
    explicit PerfObserver(Simlator &cpu) : cpu(cpu) {}

    // ROI 快照（P2.1）：每拍问一次"该不该采"，PERF_SNAP=0 时恒不采（默认行为与 P1 一致）
    void on_cycle(const CoreSnapshot &, const CoreSnapshot &) override {
        cpu.get_perf().on_cycle(cpu.get_statistic().cycle_nr);
    }

    // 提交级派生（P1.3）：每条退休指令一次。口径与 RTL 计数器不同源（§3.4），只并列展示
    void on_commit(const CoreSnapshot &before) override {
        cpu.get_perf().on_commit(cpu.get_statistic().cycle_nr, before.inst, before.pc, before.next_pc);
    }

private:
    Simlator &cpu;
};

}  // namespace

std::unique_ptr<CommitObserver> make_perf_observer(Simlator &cpu) {
    return std::unique_ptr<CommitObserver>(new PerfObserver(cpu));
}

#else

std::unique_ptr<CommitObserver> make_perf_observer(Simlator &) {
    return nullptr;  // make PERF=1 才有性能报告
}

#endif
