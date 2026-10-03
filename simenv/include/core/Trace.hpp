#pragma once
// =============================================================================
// Trace.hpp —— 统一 trace 基础设施（T1，设计见 docs/Trace_design.md）
// =============================================================================

#include "BuildConfig.h"
#include "core/Config.hpp"   // T3：TRACE_* / WAVE_* 运行期参数（TraceConfig）
#include <cstddef>
#include <cstdint>
#include <cstdio>

// 任一 trace kind 被编译进来 = 需要 capstone 反汇编（src/utils/disasm.cpp 的守卫）
#define SIM_TRACE_ANY (SIM_ITRACE || SIM_MTRACE || SIM_DTRACE || SIM_FTRACE)

class Simlator;   // trace_event() 只用到引擎的引用（统计口径 / Tracer），不 include Simlator.hpp

// -----------------------------------------------------------------------------
// 记录类别：位掩码（运行期 TRACE_KINDS=IMDE 也用同一套掩码，T3 接）
// -----------------------------------------------------------------------------
enum TraceKind : uint32_t {
    TRACE_I   = 1u << 0,   // 指令退休
    TRACE_M   = 1u << 1,   // 访存（读/写）
    TRACE_D   = 1u << 2,   // 设备/外设访问
    TRACE_E   = 1u << 3,   // 事件（difftest mismatch / 看门狗 / 监视点 / trap）
    TRACE_F   = 1u << 4,   // 函数调用/返回
    TRACE_ALL = TRACE_I | TRACE_M | TRACE_D | TRACE_E | TRACE_F,
};

const char *trace_kind_name(uint32_t kind);

uint32_t trace_kinds_parse(const char *letters, char *err, size_t errcap);

static constexpr uint32_t kTraceTextMax    = 160;   // 各 kind 的格式化缓冲（含 NUL）；也是一行文本的上限
static constexpr uint32_t kTraceLineWidth  = 191;   // 环里一行的宽度（不足补**空格**）
static constexpr uint32_t kTraceEntrySize  = kTraceLineWidth + 1;   // 191 + '\n' = 192（尺寸不变）
static constexpr uint32_t kTraceHeaderText = 192;   // header 的注释行（≤190 内容 + 空格填充 + '\n'）
static constexpr uint32_t kTraceHeaderStats = 64;   // header 的计数行（"count=... next=...\n"）
static constexpr uint32_t kTraceColsText   = 192;   // header 的列名行（≤190 内容 + 空格填充 + '\n'）
static constexpr uint32_t kTraceColsWidth  = kTraceColsText - 1;   // 列名行的**文本**宽度（191，不含 '\n'）
                                                                   // —— fputs_trimmed() 要的是它，别把缓冲长度（192）传进去
static constexpr uint32_t kTraceHeaderSize = kTraceHeaderText + kTraceHeaderStats + kTraceColsText;  // 448

// -----------------------------------------------------------------------------
// 记录行的列布局（§3.1，所有 kind 一致）：
//   第 1..5 列定宽（kind/cycle/inst_nr/pc/inst），第 6 列 body 定宽到 kTraceBodyWidth，
//   第 7 列 note 因此从固定列开始 —— 于是 `; rd<=val`、`R M[..]`、`skip_ref` 这些尾注
//   在不同 kind、不同行长度的行之间都对齐（列名行与各 kind 的格式串都按这套起点写）。
//
//   col  0 |  1 | 2..11   |12|13..22   |23|24..31|32|33..40|41|42..67  |68…
//        # |    | cycle   |  | inst_nr |  | pc    |  | inst  |  | body   |note…
//   （col 0 只有 1 字符，放不下 "kind"，所以列名行在那里放 '#' —— 行本身仍是注释）
// -----------------------------------------------------------------------------
static constexpr uint32_t kColKind        = 0;    // 1 字符：I/M/D/E/F
static constexpr uint32_t kColCycle       = 2;    // %010（十进制）
static constexpr uint32_t kColInstNr      = 13;   // %010
static constexpr uint32_t kColPc          = 24;   // %08x（小写）
static constexpr uint32_t kColInst        = 33;   // %08x（小写）
static constexpr uint32_t kColBody        = 42;   // 反汇编/设备描述，自由文本，右侧补空格到 kTraceBodyWidth
static constexpr uint32_t kTraceBodyWidth = 26;   // body 列宽（42..67）
static constexpr uint32_t kColNote        = kColBody + kTraceBodyWidth;       // 68：note 的首字符列
// 注：I 行的 note 自带 `; ` 前缀（沿用迁移前 ITRACE 的写法），所以它的**值**在第 70 列，
//     而 M/D/E/F 行的 note 直接在第 68 列开始 —— 与列名行里的 `note` 对齐。

struct TraceEntry {
    char line[kTraceEntrySize];   // 定宽文本行：空格填充 + '\n'（文件里**不含任何 NUL 字节**）
};
static_assert(sizeof(TraceEntry) == kTraceEntrySize, "TraceEntry must stay 192 B");

// header 同样全是文本：三行（注释行 / 计数行 / 列名行；都对人类可读，也能正则解析）。
// 列名行紧跟在计数行之后、在首条记录之前 —— 这样 `cat`/`head -3` 就能看出每一列是什么。
struct TraceFileHeader {
    char head[kTraceHeaderText];    // "#SIMTRACE v2 ring=1024 kinds=IMDE isa=... prog=... args=..." + '\n'
    char stats[kTraceHeaderStats];  // "count=0000000000000000555 next=0000000000000000555\n"
    char cols[kTraceColsText];      // "#    cycle      inst_nr    pc       inst     body … note" + '\n'
};
static_assert(sizeof(TraceFileHeader) == kTraceHeaderSize, "TraceFileHeader must stay 448 B");

// -----------------------------------------------------------------------------
// 反汇编（capstone，实现 src/utils/disasm.cpp）：trace 各 kind 共用。
// T1 前它是 ITRACE 私有的 InstTracer 方法（include/monitor/itrace.hpp，已删）。
// -----------------------------------------------------------------------------
void trace_init_disasm();
void trace_disassemble(char *str, int size, uint64_t pc, const uint8_t *code, int nbyte);
void trace_format_body(char *body, size_t cap, uint32_t pc, uint32_t inst);
void trace_body_note(char *dst, size_t cap, const char *body, const char *note);

struct TraceFilter {
    uint64_t from_cycle = 0;              // TRACE_FROM_CYCLE=<n>（下界，含）
    uint64_t from_inst  = 0;              // TRACE_FROM_INST=<n>（下界，含）
    uint64_t to_cycle   = UINT64_MAX;     // TRACE_TO_CYCLE=<n>（上界，含；默认无上界）
    uint64_t to_inst    = UINT64_MAX;     // TRACE_TO_INST=<n>（上界，含；默认无上界）
    uint32_t pc_lo      = 0;              // TRACE_PC=<lo>-<hi>
    uint32_t pc_hi      = 0xffffffffu;
    uint32_t addr_lo    = 0;              // TRACE_ADDR=<lo>-<hi>（只作用于 M/D 行）
    uint32_t addr_hi    = 0xffffffffu;
};

// -----------------------------------------------------------------------------
// Tracer：环缓冲 + 落盘。无编译期开关（开关只决定"有没有人来 record"）。
// -----------------------------------------------------------------------------
class Tracer {
public:
    // 一次记录的输入（避免长参数表；T2 起 M/D/E/F 共用）
    struct Record {
        uint32_t    kind    = TRACE_I;
        uint64_t    cycle   = 0;
        uint64_t    inst_nr = 0;
        uint32_t    pc      = 0;
        uint32_t    inst    = 0;
        int32_t     len     = 0;
        uint32_t    addr    = 0;        // M/D 行的访存地址（**只用于 TRACE_ADDR 过滤**，不进条目）
        const char *text    = nullptr;  // 进环的一整行（纯文本，§3.1）
        const char *echo    = nullptr;
    };

    Tracer();
    ~Tracer();
    Tracer(const Tracer &) = delete;
    Tracer &operator=(const Tracer &) = delete;

    void set_prog(const char *img_name);
    const char *prog() const { return prog_; }

    void configure(const TraceConfig &cfg);

    uint32_t kinds() const { return kinds_; }
    void set_kinds(uint32_t mask) { kinds_ = mask & TRACE_ALL; }
    bool on(uint32_t kind) const { return (kinds_ & kind) != 0; }

    // 过滤（§3.4）：kind 位 + cycle/inst 窗口 [from, to] + pc 范围（M/D 还看 addr）
    bool wanted(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc) const;
    bool wanted_mem(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc, uint32_t addr) const;
    const TraceFilter &filter() const { return filter_; }

    bool to_stdout() const { return to_stdout_; }      // TRACE_STDOUT=1（默认 0：只落盘，不刷屏）
    bool dump_on_exit() const { return dump_on_exit_; }// TRACE_DUMP=1

    void record(const Record &r);

    void dump(FILE *fp = stdout);

    // 落盘路径（空串 = 还没建文件/不记）；首次 record 时确定
    const char *path() const { return path_; }
    uint32_t capacity() const { return (uint32_t)TRACE_RING; }
    uint64_t count() const { return count_; }

    void close();  // munmap + close（幂等；析构会调）

private:
    bool open();        // 建/清空环形文件并 mmap（幂等；失败则本 run 退化为不记，不炸仿真）
    void build_path();  // TRACE_FILE= 参数 > TRACE_FILE 环境变量 > SIM_BIN_DIR > /proc/self/exe
    bool wanted_full(const Record &r) const;   // record() 里的兜底过滤（调用方漏判也不会记错）
    void set_stats(TraceFileHeader *h, uint64_t count, uint64_t next);  // 覆盖计数行（定宽文本）
    TraceFileHeader *hdr() const { return (TraceFileHeader *)map_; }
    TraceEntry *entry(uint64_t idx) const;

    char       path_[512];
    char       file_override_[512];  // TRACE_FILE= 参数（T3）；空 = 没给
    char       prog_[64];
    uint32_t   kinds_ = 0;
    TraceFilter filter_;
    bool       to_stdout_    = false;
    bool       dump_on_exit_ = false;
    bool       dumped_       = false;
    uint64_t   count_ = 0;   // hdr()->count 的镜像（未建文件时用于早退）
    void      *map_   = nullptr;
    size_t     map_size_ = 0;
    int        fd_ = -1;
};

// -----------------------------------------------------------------------------
// E（事件）行：difftest mismatch / 看门狗 / 监视点 / BAD TRAP / 致命 MMIO时调用
// -----------------------------------------------------------------------------
void trace_event(Simlator *cpu, uint32_t pc, uint32_t inst, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

