// =============================================================================
// 观察者装配（S3，见 README §3.3/§6）
// =============================================================================
#include "Simlator.hpp"
#include "core/Observer.hpp"

void Simlator::attach_observers() {
    // 工厂在特征关闭时返回 nullptr，这里统一过滤，引擎不必知道开关的存在
    if (auto obs = make_watchdog_observer(*this)) {
        observers.push_back(std::move(obs));
    }
    if (auto obs = make_difftest_observer(*this)) {
        observers.push_back(std::move(obs));
    }
    if (auto obs = make_watchpoint_observer(*this)) {
        observers.push_back(std::move(obs));
    }
    if (auto obs = make_itrace_observer(*this)) {
        observers.push_back(std::move(obs));
    }
    if (auto obs = make_perf_observer(*this)) {
        observers.push_back(std::move(obs));
    }
}
