// =============================================================================
// config.cpp —— Config::parse 的实现（S4，接口见 core/Config.hpp、规划见 README §6）
// =============================================================================
#include "core/Config.hpp"
#include "core/Trace.hpp"   // T3：trace_kinds_parse（kind 字母表只在 trace 子系统里）

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <getopt.h>
#include <limits>

namespace {

uint64_t to_uint64(const char *s, const std::string &what) {
    if (*s == '\0') {
        fprintf(stderr, "ERROR: %s expects a number\n", what.c_str());
        exit(1);
    }
    char *end = nullptr;
    unsigned long long v = strtoull(s, &end, 10);
    if (*end != '\0') {
        fprintf(stderr, "ERROR: %s expects a number, got '%s'\n", what.c_str(), s);
        exit(1);
    }
    return (uint64_t)v;
}

int to_int(const char *s, const std::string &what) {
    uint64_t v = to_uint64(s, what);
    if (v > (uint64_t)std::numeric_limits<int>::max()) {
        fprintf(stderr, "ERROR: %s is too large: %s\n", what.c_str(), s);
        exit(1);
    }
    return (int)v;
}

// TRACE_PC= / TRACE_ADDR= 的地址一律按**十六进制**收（代码/日志里地址都是 0x…：
// `TRACE_PC=80000000-80000fff`，也可以写 0x 前缀）。
uint32_t to_uint32_hex(const char *s, const std::string &what) {
    if (*s == '\0') {
        fprintf(stderr, "ERROR: %s expects a hex address\n", what.c_str());
        exit(1);
    }
    char *end = nullptr;
    unsigned long v = strtoul(s, &end, 16);
    if (*end != '\0' || v > 0xfffffffful) {
        fprintf(stderr, "ERROR: %s expects a hex address, got '%s'\n", what.c_str(), s);
        exit(1);
    }
    return (uint32_t)v;
}

// <lo>-<hi>：只写一个地址表示"只匹配这一个地址"（lo == hi）。
void parse_range(const char *val, std::optional<uint32_t> &lo, std::optional<uint32_t> &hi,
                 const std::string &what) {
    const char *dash = strchr(val, '-');
    if (dash == nullptr) {
        lo = hi = to_uint32_hex(val, what);
        return;
    }
    const std::string a(val, (size_t)(dash - val));
    const char *b = dash + 1;
    lo = to_uint32_hex(a.c_str(), what);
    hi = to_uint32_hex(b, what);
    if (*lo > *hi) {
        fprintf(stderr, "ERROR: %s low bound is above high bound: %s\n", what.c_str(), val);
        exit(1);
    }
}

bool to_bool01(const char *s, const std::string &what) {
    uint64_t v = to_uint64(s, what);
    if (v > 1) {
        fprintf(stderr, "ERROR: %s expects 0 or 1, got '%s'\n", what.c_str(), s);
        exit(1);
    }
    return v != 0;
}

}  // namespace

void RunConfig::parse(int argc, char **argv) {
    prog_ = (argc > 0) ? argv[0] : "npc";
    const char *vcd_env = getenv("VCD_FILE");
    vcd_file_ = (vcd_env != nullptr && vcd_env[0] != '\0') ? vcd_env : "waveform.fst";

    static const struct option table[] = {
        {"batch", no_argument,       nullptr, 'b'},
        {"log",   required_argument, nullptr, 'l'},
        {"diff",  required_argument, nullptr, 'd'},
        {"port",  required_argument, nullptr, 'p'},
        {"help",  no_argument,       nullptr, 'h'},
        {"elf",   required_argument, nullptr, 'e'},
        {nullptr, 0,                 nullptr, 0},
    };
    int o;
    while ((o = getopt_long(argc, argv, "-bhl:d:p:e:", table, nullptr)) != -1) {
        switch (o) {
            case 'b': batch_ = true; break;
            case 'l': log_file_ = optarg; break;
            case 'd': diff_so_ = optarg; break;
            case 'p': difftest_port_ = to_int(optarg, "--port"); break;
            case 'e': elf_file_ = optarg; break;
            case 'h': usage(); exit(0);
            case 1: positional(optarg); break;   // 非选项：镜像 / KEY=value / +plusarg
            default: usage(); exit(1);           // 认不出的选项（getopt 已把原因打到 stderr）
        }
    }

    // 过滤窗口的两端是分开给的（KEY=value 的先后顺序不该带语义），所以在所有参数收完之后一次性校验：
    // 上界低于下界 = 一条都记不到。与其静默跑出一份空环，不如当场报错（与 TRACE_PC 的 lo>hi 同一风格）。
    if (trace_cfg.from_cycle && trace_cfg.to_cycle && *trace_cfg.from_cycle > *trace_cfg.to_cycle) {
        bad("TRACE_FROM_CYCLE= is above TRACE_TO_CYCLE=");
    }
    if (trace_cfg.from_inst && trace_cfg.to_inst && *trace_cfg.from_inst > *trace_cfg.to_inst) {
        bad("TRACE_FROM_INST= is above TRACE_TO_INST=");
    }

    // 文件名：std::filesystem::path::filename() 取代 S4 前的 strrchr('/', ...)（含"路径不带 /"的情形）
    img_name_ = std::filesystem::path(img_path_).filename().string();
}

void RunConfig::positional(const char *arg) {
    if (arg[0] == '+') {
        return;  // +xxx=yyy：RTL 的 $value$plusargs，本文件不解释
    }
    const char *eq = strchr(arg, '=');
    if (eq != nullptr) {
        const std::string key(arg, (size_t)(eq - arg));
        const char *val = eq + 1;
        if (key == "CYCLES") {
            cycle_max_ = to_int(val, "CYCLES=");
        } else if (key == "STALL") {
            stall_max_ = to_uint64(val, "STALL=");
        } else if (key == "VCD") {
            vcd_file_ = val;
        } else if (key == "TRACE_FILE") {
            trace_cfg.file = val;
        } else if (key == "TRACE_KINDS") {
            char err[128];
            uint32_t mask = trace_kinds_parse(val, err, sizeof(err));
            if (mask == 0) {
                bad(err);   // 字母表非法 / 空集合
            }
            trace_cfg.kinds = mask;
        } else if (key == "TRACE_FROM_CYCLE") {
            trace_cfg.from_cycle = to_uint64(val, "TRACE_FROM_CYCLE=");
        } else if (key == "TRACE_FROM_INST") {
            trace_cfg.from_inst = to_uint64(val, "TRACE_FROM_INST=");
        } else if (key == "TRACE_TO_CYCLE") {
            trace_cfg.to_cycle = to_uint64(val, "TRACE_TO_CYCLE=");
        } else if (key == "TRACE_TO_INST") {
            trace_cfg.to_inst = to_uint64(val, "TRACE_TO_INST=");
        } else if (key == "TRACE_PC") {
            parse_range(val, trace_cfg.pc_lo, trace_cfg.pc_hi, "TRACE_PC=");
        } else if (key == "TRACE_ADDR") {
            parse_range(val, trace_cfg.addr_lo, trace_cfg.addr_hi, "TRACE_ADDR=");
        } else if (key == "TRACE_STDOUT") {
            trace_cfg.to_stdout = to_bool01(val, "TRACE_STDOUT=");
        } else if (key == "TRACE_DUMP") {
            trace_cfg.dump = to_bool01(val, "TRACE_DUMP=");
        } else if (key == "WAVE_SLICE") {
            trace_cfg.wave_slice = to_uint64(val, "WAVE_SLICE=");
        } else if (key == "WAVE_KEEP") {
            trace_cfg.wave_keep = to_int(val, "WAVE_KEEP=");
            if (trace_cfg.wave_keep <= 0) {
                bad("WAVE_KEEP= must be >= 1");
            }
        } else if (key == "PERF_JSON") {
            perf_cfg.json = to_bool01(val, "PERF_JSON=");
        } else if (key == "PERF_DETAIL") {
            perf_cfg.detail = to_int(val, "PERF_DETAIL=");
            if (perf_cfg.detail < 0 || perf_cfg.detail > 2) {
                bad("PERF_DETAIL= must be 0, 1 or 2");
            }
        } else if (key == "PERF_SNAP") {
            perf_cfg.snap = to_uint64(val, "PERF_SNAP=");
        } else if (key == "PERF_CHECK_EXIT") {
            perf_cfg.check_exit = to_bool01(val, "PERF_CHECK_EXIT=");
        } else {
            bad("unknown simulator parameter '" + std::string(arg) + "'");
        }

        if (key.compare(0, 6, "TRACE_") == 0 || key.compare(0, 5, "WAVE_") == 0) {
            trace_cfg.given = true;
        }
        return;
    }
    if (!img_path_.empty()) {
        bad("only one image is expected, got '" + std::string(arg) + "' after '" + img_path_ + "'");
    }
    img_path_ = arg;
}

void RunConfig::bad(const std::string &msg) const {
    fprintf(stderr, "ERROR: %s\n", msg.c_str());
    usage();
    exit(1);
}

void RunConfig::usage() const {
    printf("Usage: %s [OPTION...] IMAGE\n\n", prog_.c_str());
    printf("\t-b,--batch              run with batch mode\n");
    printf("\t-l,--log=FILE           output log to FILE\n");
    printf("\t-d,--diff=REF_SO        run DiffTest with reference REF_SO\n");
    printf("\t-p,--port=PORT          run DiffTest with port PORT\n");
    printf("\t-e,--elf=ELF_FILE       load ELF_FILE as program\n");
    printf("\tSTALL=<cycles>          watchdog: abort after <cycles> cycles without a committed\n");
    printf("\t                        instruction (0 = off, default %lu)\n", (unsigned long)kDefaultStallCycles);
    printf("\tCYCLES=<cycles>         watchdog: abort after <cycles> cycles in total (0 = off)\n");
    printf("\tVCD=<file>              dump FST waveform to <file> (only with make TRACE=1)\n");
    printf("\tTRACE_FILE=<path>       unified trace ring file (default: "
           "$(BUILD_DIR)/<isa>-<platform>-<prog>.trace)\n");
    printf("\tTRACE_KINDS=<IMDEF>     record only these kinds (default: all compiled in)\n");
    printf("\tTRACE_FROM_CYCLE=<n>    drop records before cycle <n> (default 0)\n");
    printf("\tTRACE_TO_CYCLE=<n>      drop records after cycle <n> (default: no upper bound)\n");
    printf("\tTRACE_FROM_INST=<n>     drop records before retired instruction <n> (default 0)\n");
    printf("\tTRACE_TO_INST=<n>       drop records after retired instruction <n> (default: no upper bound)\n");
    printf("\tTRACE_PC=<lo>-<hi>      drop records with pc outside this hex range\n");
    printf("\tTRACE_ADDR=<lo>-<hi>    drop M/D records with address outside this hex range\n");
    printf("\tTRACE_STDOUT=0|1        echo records to stdout, including the legacy ITRACE line format\n");
    printf("\t                        (default 0 = write the ring file only)\n");
    printf("\tTRACE_DUMP=0|1          dump the ring on normal exit (default 0)\n");
    printf("\tWAVE_SLICE=<cycles>     roll the FST into <file>_catNNNN.fst every N cycles (0 = off)\n");
    printf("\tWAVE_KEEP=<k>           keep only the last k FST slices (default 4)\n");
    printf("\tPERF_DETAIL=0|1|2       perf report detail: totals / per module / per counter (default 1)\n");
    printf("\tPERF_JSON=0|1           also dump the perf snapshot as JSON (default 0)\n");
    printf("\tPERF_SNAP=<cycles>      perf ROI snapshot every N cycles, 0 = only at the end (default 0)\n");
    printf("\tPERF_CHECK_EXIT=0|1     exit non-zero when a perf identity check fails (default 0)\n");

    printf("\t+xxx=yyy                passed through to the RTL ($value$plusargs)\n");
    printf("\n");
}
