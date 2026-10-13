#pragma once
// =============================================================================
// Config.hpp —— 运行期配置（S4：命令行解析的唯一入口，见 README §6）
// =============================================================================

#include <cstdint>
#include <optional>
#include <string>

// 看门狗默认阈值：连续多少个周期没有指令退休，就认为程序跑飞或核/总线卡死。
constexpr uint64_t kDefaultStallCycles = 200000;
using std::string;
using std::optional;

struct TraceConfig {
    bool                       given = false;   // 显式给过任何 TRACE_*/WAVE_* 参数
    optional<string> file;            // TRACE_FILE=<path>
    optional<uint32_t>    kinds;           // TRACE_KINDS=IMDE → kind 掩码
    optional<uint64_t>    from_cycle;      // TRACE_FROM_CYCLE=<n>（下界，含）
    optional<uint64_t>    from_inst;       // TRACE_FROM_INST=<n>（下界，含）
    optional<uint64_t>    to_cycle;        // TRACE_TO_CYCLE=<n>（上界，含）
    optional<uint64_t>    to_inst;         // TRACE_TO_INST=<n>（上界，含）
    optional<uint32_t>    pc_lo, pc_hi;    // TRACE_PC=<lo>-<hi>（十六进制）
    optional<uint32_t>    addr_lo, addr_hi;// TRACE_ADDR=<lo>-<hi>（只作用于 M/D 行）
    bool                       to_stdout = false;  // TRACE_STDOUT=1：逐条回显到 stdout（默认 0 = 只落盘）
    bool                       dump      = false;  // TRACE_DUMP=1：正常结束 dump 环
    uint64_t                   wave_slice = 0;     // WAVE_SLICE=<cycles>（单个波形切片文件周期数，0 = 单文件）
    int                        wave_keep  = 4;     // WAVE_KEEP=<k>：只留最近 k 片
};

struct PerfConfig {
    bool     json       = false;   // PERF_JSON=1：额外落盘 JSON（<PERF_FILE>.json / stdout）
    int      detail     = 1;       // PERF_DETAIL=0|1|2：总览 / 分模块 / 逐计数器
    uint64_t snap       = 0;       // PERF_SNAP=<cycles>：ROI 快照间隔（0 = 只在结束时采一次）
    bool     check_exit = false;   // PERF_CHECK_EXIT=1：恒等式校验失败 → 非 0 退出
};

class RunConfig {

private:
    void positional(const char *arg);                     // 非选项参数分类：镜像 / KEY=value / +plusarg
    [[noreturn]] void bad(const string &msg) const;  // 报错：stderr 消息 + usage + exit(1)
    void usage() const;

    string prog_;   // argv[0]，usage 用
    string img_path_;
    string img_name_;
    string vcd_file_;
    int cycle_max_ = 0;
    uint64_t stall_max_ = kDefaultStallCycles;
    bool batch_ = false;
    TraceConfig trace_cfg;
    PerfConfig perf_cfg;
    optional<string> log_file_;
    optional<string> diff_so_;
    optional<string> elf_file_;
    int difftest_port_ = 1234;

public:
    void parse(int argc, char **argv);

    // --- 镜像 ---
    const string &img_path() const { return img_path_; }   // 相对/绝对都收（S4 前只收 /home*）
    const string &img_name() const { return img_name_; }   // 文件名（std::filesystem::path::filename）

    // --- 引擎开关 ---
    int cycle_max() const { return cycle_max_; }               // CYCLES=n
    uint64_t stall_max() const { return stall_max_; }          // STALL=n
    const string &vcd_file() const { return vcd_file_; }  // VCD=path，缺省取环境变量 VCD_FILE

    // --- Trace / WaveTrace 运行期参数（T3；语义见 TraceConfig 的注释）---
    const TraceConfig &m_trace_cfg() const { return trace_cfg; }

    // --- 性能报告的运行期参数（P1；语义见 PerfConfig 的注释）---
    // 归属：这些开关只影响"打多少"，不影响"采什么"（采集在 RTL，见 docs/Perf_design.md §3.3）
    const PerfConfig &perf() const { return perf_cfg; }

    // --- 监视器选项（未给出 = nullopt）---
    bool batch() const { return batch_; }
    const optional<string> &log_file() const { return log_file_; }
    const optional<string> &diff_so() const { return diff_so_; }
    const optional<string> &elf_file() const { return elf_file_; }
    int difftest_port() const { return difftest_port_; }

    // 供 printf 的 %s 用：nullopt → nullptr（glibc 印成 "(null)"，与 S4 前一致）
    static const char *c_str_or_null(const optional<string> &s) {
        return s.has_value() ? s->c_str() : nullptr;
    }
};
