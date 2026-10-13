#pragma once
// =============================================================================
// 每拍观察者接口（S3，见 README §3.3/§6）
// =============================================================================

#include <memory>
#include "core/IDut.hpp"  // CoreSnapshot

class Simlator;  // 观察者只经引擎的公开接口读状态（统计 / PC / 配置），不碰私有成员

class CommitObserver {
public:
    virtual ~CommitObserver() = default;

    // 本功能的运行期资源初始化（S4 偏差 4）：只调一次，位置见 monitor.cpp 的 init_observers()
    virtual void on_init() {}

    // 打印异常/看门狗诊断报告时调用（S4 偏差 5）：功能把自己的诊断信息追加到报告里
    virtual void on_report() {}

    // 仿真复位时调用（Simlator::reset()）：观察者把"随仿真重新开始"的状态清零
    virtual void on_reset() {}

    // 每拍调用一次（时钟沿之后、npc_state 更新之前），无论本拍是否有指令退休
    virtual void on_cycle(const CoreSnapshot &before, const CoreSnapshot &after) {
        (void)before;
        (void)after;
    }

    // 仅"本拍有指令退休"（before.fire && !before.in_reset）时调用
    virtual void on_commit(const CoreSnapshot &before) { (void)before; }
};

// -----------------------------------------------------------------------------
// 工厂：每个功能在**自己的实现文件**里用 `#if SIM_XXX` 决定是否返回对象，关掉时返回
// -----------------------------------------------------------------------------
std::unique_ptr<CommitObserver> make_watchdog_observer(Simlator &cpu);    // src/monitor/watchdog.cpp
std::unique_ptr<CommitObserver> make_difftest_observer(Simlator &cpu);    // src/cpu/dut.cpp（#if SIM_DIFFTEST）
std::unique_ptr<CommitObserver> make_watchpoint_observer(Simlator &cpu);  // src/monitor/sdb/watchpoint.cpp（#if SIM_WATCHPOINT）
std::unique_ptr<CommitObserver> make_itrace_observer(Simlator &cpu);      // src/monitor/itrace.cpp（#if SIM_ITRACE）
std::unique_ptr<CommitObserver> make_perf_observer(Simlator &cpu);        // src/monitor/perf.cpp（#if SIM_PERF）
