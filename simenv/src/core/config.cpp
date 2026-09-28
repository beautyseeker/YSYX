// =============================================================================
// config.cpp —— Config::parse 的实现（S4，接口见 core/Config.hpp、规划见 README §6）
// =============================================================================
#include "core/Config.hpp"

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

}  // namespace

void Config::parse(int argc, char **argv) {
    prog_ = (argc > 0) ? argv[0] : "npc";
    const char *vcd_env = getenv("VCD_FILE");
    vcd_file_ = (vcd_env != nullptr && vcd_env[0] != '\0') ? vcd_env : "waveform.vcd";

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

    // 文件名：std::filesystem::path::filename() 取代 S4 前的 strrchr('/', ...)（含"路径不带 /"的情形）
    img_name_ = std::filesystem::path(img_path_).filename().string();
}

void Config::positional(const char *arg) {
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
        } else {
            bad("unknown simulator parameter '" + std::string(arg) + "'");
        }
        return;
    }
    if (!img_path_.empty()) {
        bad("only one image is expected, got '" + std::string(arg) + "' after '" + img_path_ + "'");
    }
    img_path_ = arg;
}

void Config::bad(const std::string &msg) const {
    fprintf(stderr, "ERROR: %s\n", msg.c_str());
    usage();
    exit(1);
}

void Config::usage() const {
    printf("Usage: %s [OPTION...] IMAGE\n\n", prog_.c_str());
    printf("\t-b,--batch              run with batch mode\n");
    printf("\t-l,--log=FILE           output log to FILE\n");
    printf("\t-d,--diff=REF_SO        run DiffTest with reference REF_SO\n");
    printf("\t-p,--port=PORT          run DiffTest with port PORT\n");
    printf("\t-e,--elf=ELF_FILE       load ELF_FILE as program\n");
    printf("\tSTALL=<cycles>          watchdog: abort after <cycles> cycles without a committed\n");
    printf("\t                        instruction (0 = off, default %lu)\n", (unsigned long)kDefaultStallCycles);
    printf("\tCYCLES=<cycles>         watchdog: abort after <cycles> cycles in total (0 = off)\n");
    printf("\tVCD=<file>              dump waveform to <file> (only with make TRACE=1)\n");
    printf("\t+xxx=yyy                passed through to the RTL ($value$plusargs)\n");
    printf("\n");
}
