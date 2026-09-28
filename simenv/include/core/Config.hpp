#pragma once
// =============================================================================
// Config.hpp —— 运行期配置（S4：命令行解析的唯一入口，见 README §6）
// =============================================================================

#include <cstdint>
#include <optional>
#include <string>

// 看门狗默认阈值：连续多少个周期没有指令退休，就认为程序跑飞或核/总线卡死。
constexpr uint64_t kDefaultStallCycles = 200000;

class Config {
public:
    // 命令行解析（唯一入口）：由 Simlator::init() 调一次。就地读 argv，不重排
    // （getopt_long 的 "-" 前缀模式按原顺序把非选项作为 code 1 返回）。
    void parse(int argc, char **argv);

    // --- 镜像 ---
    const std::string &img_path() const { return img_path_; }   // 相对/绝对都收（S4 前只收 /home*）
    const std::string &img_name() const { return img_name_; }   // 文件名（std::filesystem::path::filename）

    // --- 引擎开关 ---
    int cycle_max() const { return cycle_max_; }               // CYCLES=n
    uint64_t stall_max() const { return stall_max_; }          // STALL=n
    const std::string &vcd_file() const { return vcd_file_; }  // VCD=path，缺省取环境变量 VCD_FILE

    // --- 监视器选项（未给出 = nullopt）---
    bool batch() const { return batch_; }
    const std::optional<std::string> &log_file() const { return log_file_; }
    const std::optional<std::string> &diff_so() const { return diff_so_; }
    const std::optional<std::string> &elf_file() const { return elf_file_; }
    int difftest_port() const { return difftest_port_; }

    // 供 printf 的 %s 用：nullopt → nullptr（glibc 印成 "(null)"，与 S4 前一致）
    static const char *c_str_or_null(const std::optional<std::string> &s) {
        return s.has_value() ? s->c_str() : nullptr;
    }

private:
    void positional(const char *arg);                     // 非选项参数分类：镜像 / KEY=value / +plusarg
    [[noreturn]] void bad(const std::string &msg) const;  // 报错：stderr 消息 + usage + exit(1)
    void usage() const;

    std::string prog_;   // argv[0]，usage 用
    std::string img_path_;
    std::string img_name_;
    std::string vcd_file_;
    int cycle_max_ = 0;
    uint64_t stall_max_ = kDefaultStallCycles;
    bool batch_ = false;
    std::optional<std::string> log_file_;
    std::optional<std::string> diff_so_;
    std::optional<std::string> elf_file_;
    int difftest_port_ = 1234;
};
