#pragma once
// =============================================================================
// Trace.hpp —— 统一 trace 基础设施（T1，设计见 docs/Trace_design.md）
// =============================================================================

#include "simconfig.h"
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

static constexpr uint32_t kTraceTextMax    = 160;   // entry.text 容量
static constexpr uint32_t kTraceEntrySize  = 192;   // 4+4+4+4 + 8+8 + 160
static constexpr uint32_t kTraceHeaderSize = 256;

struct TraceEntry {
    uint32_t kind;              // TraceKind 位（单条记录只会有一位）
    uint32_t pc;
    uint32_t inst;              // 机器指令
    int32_t  len;               // 访存/指令字节数（I 行 = 4，非访存类 = 0）
    uint64_t cycle;             // 口径 = statistic.cycle_nr
    uint64_t inst_nr;           // 口径 = statistic.inst_nr（第几条**退休**指令）
    char     text[kTraceTextMax];  // §3.1 格式的一整行：无 ANSI、无制表符、无换行
};
static_assert(sizeof(TraceEntry) == kTraceEntrySize, "TraceEntry must stay 192 B");

struct TraceFileHeader {
    char     magic[16];         // "SIMTRACE" + NUL 填充
    uint32_t version;           // 1
    uint32_t entry_size;        // kTraceEntrySize
    uint32_t nents;             // 环容量 = TRACE_RING
    uint32_t kind_mask;         // 本次使能的 kind 集合
    char     isa[16];           // riscv32e
    char     platform[16];      // npc / soc
    char     prog[64];          // 镜像名（去扩展名/去 -<isa>-<platform> 后缀）
    char     build_time[32];    // __DATE__ " " __TIME__
    char     args[64];          // TRACE_* 参数摘要（T3 起填），便于复现
    uint64_t count;             // 已写入总条数（先写 entry、再更新它，§4.1 的顺序保证）
    uint64_t next;              // 下一条写入位置 = count % nents
    uint64_t reserved[2];       // 补足 256 B
};
static_assert(sizeof(TraceFileHeader) == kTraceHeaderSize, "TraceFileHeader must stay 256 B");

// -----------------------------------------------------------------------------
// 反汇编（capstone，实现 src/utils/disasm.cpp）：trace 各 kind 共用。
// T1 前它是 ITRACE 私有的 InstTracer 方法（include/monitor/itrace.hpp，已删）。
// -----------------------------------------------------------------------------
void trace_init_disasm();
void trace_disassemble(char *str, int size, uint64_t pc, const uint8_t *code, int nbyte);
void trace_format_body(char *body, size_t cap, uint32_t pc, uint32_t inst);

struct TraceFilter {
    uint64_t from_cycle = 0;              // TRACE_FROM_CYCLE=<n>
    uint64_t from_inst  = 0;              // TRACE_FROM_INST=<n>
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

    // 过滤（§3.4）：kind 位 + cycle/inst 下界 + pc 范围（M/D 还看 addr）
    bool wanted(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc) const;
    bool wanted_mem(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc, uint32_t addr) const;
    const TraceFilter &filter() const { return filter_; }

    bool to_stdout() const { return to_stdout_; }      // TRACE_STDOUT=1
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

