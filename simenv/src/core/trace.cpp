// =============================================================================
// trace.cpp —— 统一 trace 基础设施的实现（T1，设计见 docs/Trace_design.md §4）
// -----------------------------------------------------------------------------
// 环本体就活在 mmap 出来的文件里：进程被 SIGSEGV / abort() / kill 杀掉时，内核对
// 脏页照常回写，所以"崩溃前最后 N 条"**不需要任何 atexit / 信号钩子**就能留在磁盘上
// mmap保证了崩溃时的内存快照与磁盘数据一致性
// =============================================================================
#include "core/Trace.hpp"
#include "Simlator.hpp"   // trace_event()：引擎的统计口径（cycle/inst_nr）与 Tracer 访问器
#include "common.h"   // str() 宏：把 Makefile 注入的 ISA / PLATFORM 变成字面量

#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <inttypes.h>
#include <strings.h>  // strcasecmp（镜像名里的平台是 SoC，比较要忽略大小写）
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

const char *trace_kind_name(uint32_t kind) {
    switch (kind) {
        case TRACE_I: return "I";
        case TRACE_M: return "M";
        case TRACE_D: return "D";
        case TRACE_E: return "E";
        case TRACE_F: return "F";
        default:      return "?";
    }
}

// 掩码 → "IMDE"（顺序固定 I/M/D/E/F；只给回显与告警用）
const char *kind_letters(uint32_t mask, char *buf, size_t cap) {
    size_t n = 0;
    for (uint32_t k = TRACE_I; k <= TRACE_F && n + 1 < cap; k <<= 1) {
        if ((mask & k) != 0) {
            buf[n++] = trace_kind_name(k)[0];
        }
    }
    buf[n] = '\0';
    return buf;
}

uint32_t trace_kinds_parse(const char *letters, char *err, size_t errcap) {
    uint32_t mask = 0;
    for (const char *p = letters; *p != '\0'; ++p) {
        switch (*p) {
            case 'I': case 'i': mask |= TRACE_I; break;
            case 'M': case 'm': mask |= TRACE_M; break;
            case 'D': case 'd': mask |= TRACE_D; break;
            case 'E': case 'e': mask |= TRACE_E; break;
            case 'F': case 'f': mask |= TRACE_F; break;
            default:
                snprintf(err, errcap, "TRACE_KINDS expects letters in IMDE, got '%c'", *p);
                return 0;
        }
    }
    if (mask == 0) {
        snprintf(err, errcap, "TRACE_KINDS expects at least one of I/M/D/E (got '')");
    }
    return mask;
}

namespace {

uint32_t compiled_kinds() {
    uint32_t mask = 0;
#if SIM_ITRACE
    mask |= TRACE_I;
#endif
#if SIM_MTRACE
    mask |= TRACE_M;
#endif
#if SIM_DTRACE
    mask |= TRACE_D;
#endif
#if SIM_FTRACE
    mask |= TRACE_F;
#endif
    // E（事件）是"诊断上下文"，只要有任何 kind 在用就一并记（T2 接具体事件源后再细化）
    if (mask != 0) {
        mask |= TRACE_E;
    }
    return mask;
}

void str_lower(char *s) {
    for (; *s != '\0'; ++s) {
        if (*s >= 'A' && *s <= 'Z') {
            *s = (char)(*s - 'A' + 'a');
        }
    }
}

// §4.3：<prog> = 镜像名去目录、去扩展名，**并去掉结尾的 `-<isa>-<platform>`**
// （不然会得到 riscv32e-npc-dummy-riscv32e-npc.trace）；无镜像时用 builtin。
void derive_prog(const char *img_name, char *out, size_t cap) {
    if (img_name == nullptr || img_name[0] == '\0') {
        snprintf(out, cap, "builtin");
        return;
    }
    const char *base = strrchr(img_name, '/');
    base = (base != nullptr) ? base + 1 : img_name;
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot != nullptr && dot != out) {
        *dot = '\0';
    }

    char plat[16];
    snprintf(plat, sizeof(plat), "%s", str(PLATFORM));
    str_lower(plat);
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "-%s-%s", str(ISA), plat);

    size_t n = strlen(out), m = strlen(suffix);
    if (n > m && strcasecmp(out + n - m, suffix) == 0) {
        out[n - m] = '\0';
    }
    if (out[0] == '\0') {
        snprintf(out, cap, "builtin");
    }
}

}  // namespace

// body 列（§3.1）：capstone 的制表符 → 单空格，去行尾空格（列宽可预测、无制表符）
void trace_format_body(char *body, size_t cap, uint32_t pc, uint32_t inst) {
#if SIM_TRACE_ANY
    trace_init_disasm();   // 幂等：M/D 的构建里没有 ITRACE 观察者来初始化 capstone（T2）
    char asm_str[128];
    trace_disassemble(asm_str, sizeof(asm_str), pc, (const uint8_t *)&inst, 4);
    size_t k = 0;
    for (const char *p = asm_str; *p != '\0' && k + 1 < cap; ++p) {
        body[k++] = (*p == '\t') ? ' ' : *p;
    }
    body[k] = '\0';
    while (k > 0 && body[k - 1] == ' ') {
        body[--k] = '\0';
    }
#else
    (void)pc;
    (void)inst;
    if (cap > 0) {
        body[0] = '\0';
    }
#endif
}

Tracer::Tracer() {
    path_[0] = '\0';
    file_override_[0] = '\0';
    prog_[0] = '\0';
    kinds_ = compiled_kinds();
}

Tracer::~Tracer() {
    close();
}

void Tracer::set_prog(const char *img_name) {
    derive_prog(img_name, prog_, sizeof(prog_));
}

void Tracer::configure(const TraceConfig &cfg) {
    if (cfg.kinds) {
        set_kinds(*cfg.kinds);
        // 请求了没编译进来的 kind：说清楚，否则"参数不生效"看起来像 bug
        const uint32_t missing = *cfg.kinds & ~compiled_kinds() & TRACE_ALL;
        if (missing != 0) {
            char buf[8];
            fprintf(stderr, "[trace] WARNING: TRACE_KINDS requests %s, which is not compiled in"
                            " (rebuild with the matching make ITRACE=1/MTRACE=1/DTRACE=1/FTRACE=1)\n",
                    kind_letters(missing, buf, sizeof(buf)));
        }
    }
    if (cfg.file) {
        snprintf(file_override_, sizeof(file_override_), "%s", cfg.file->c_str());
        snprintf(path_, sizeof(path_), "%s", file_override_);
    }
    if (cfg.from_cycle) filter_.from_cycle = *cfg.from_cycle;
    if (cfg.from_inst)  filter_.from_inst  = *cfg.from_inst;
    if (cfg.pc_lo)      filter_.pc_lo      = *cfg.pc_lo;
    if (cfg.pc_hi)      filter_.pc_hi      = *cfg.pc_hi;
    if (cfg.addr_lo)    filter_.addr_lo    = *cfg.addr_lo;
    if (cfg.addr_hi)    filter_.addr_hi    = *cfg.addr_hi;
    to_stdout_    = cfg.to_stdout;
    dump_on_exit_ = cfg.dump;

    if (!cfg.given) {
        return;
    }
    char buf[8];
    printf("[trace] kinds=%s ring=%u file=%s", kind_letters(kinds_, buf, sizeof(buf)),
           (unsigned)TRACE_RING, (cfg.file ? cfg.file->c_str() : "(default)"));
    if (filter_.from_cycle != 0) printf(" from_cycle=%" PRIu64, filter_.from_cycle);
    if (filter_.from_inst != 0)  printf(" from_inst=%" PRIu64, filter_.from_inst);
    if (filter_.pc_lo != 0 || filter_.pc_hi != 0xffffffffu) {
        printf(" pc=%08x-%08x", filter_.pc_lo, filter_.pc_hi);
    }
    if (filter_.addr_lo != 0 || filter_.addr_hi != 0xffffffffu) {
        printf(" addr=%08x-%08x", filter_.addr_lo, filter_.addr_hi);
    }
    printf(" stdout=%d dump=%d\n", to_stdout_ ? 1 : 0, dump_on_exit_ ? 1 : 0);
}

// 过滤（§3.4）：判在**格式化之前**。pc 用的是"这条记录归属的指令"的 pc（§3.3），
// M/D 行再叠一层访存地址过滤（TRACE_ADDR=）。
bool Tracer::wanted(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc) const {
    if ((kinds_ & kind) == 0) return false;
    if (cycle < filter_.from_cycle) return false;
    if (inst_nr < filter_.from_inst) return false;
    if (pc < filter_.pc_lo || pc > filter_.pc_hi) return false;
    return true;
}

bool Tracer::wanted_mem(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc,
                        uint32_t addr) const {
    if (!wanted(kind, cycle, inst_nr, pc)) return false;
    return addr >= filter_.addr_lo && addr <= filter_.addr_hi;
}

bool Tracer::wanted_full(const Record &r) const {
    if (r.kind == TRACE_M || r.kind == TRACE_D) {
        return wanted_mem(r.kind, r.cycle, r.inst_nr, r.pc, r.addr);
    }
    return wanted(r.kind, r.cycle, r.inst_nr, r.pc);
}

TraceEntry *Tracer::entry(uint64_t idx) const {
    return (TraceEntry *)((char *)map_ + kTraceHeaderSize + idx * kTraceEntrySize);
}

void Tracer::close() {
    if (map_ != nullptr) {
        munmap(map_, map_size_);  // 不需要 msync：正常退出内核也会回写（§4.2）
        map_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

// §4.3 的路径优先级：TRACE_FILE= 参数 > TRACE_FILE 环境变量 > SIM_BIN_DIR（Makefile 注入的
// $(BUILD_DIR)）> /proc/self/exe 求目录兜底。文件名 = <isa>-<platform>-<prog>.trace。
void Tracer::build_path() {
    const char *prog = (prog_[0] != '\0') ? prog_ : "builtin";
    if (file_override_[0] == '\0') {
        const char *env_file = getenv("TRACE_FILE");
        if (env_file != nullptr && env_file[0] != '\0') {
            // T1 起就有的环境变量写法（脚本/一次性实验方便）；T3 起 KEY=value 也收
            snprintf(path_, sizeof(path_), "%s", env_file);
            return;
        }
    } else {
        return;   // configure() 已把 TRACE_FILE= 参数写进 path_
    }

    char plat[16];
    snprintf(plat, sizeof(plat), "%s", str(PLATFORM));
    str_lower(plat);

    char dir[384];
    dir[0] = '\0';
    if (SIM_BIN_DIR[0] != '\0') {
        snprintf(dir, sizeof(dir), "%s", SIM_BIN_DIR);
    } else {
        char exe[384];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (n > 0) {
            exe[n] = '\0';
            char *slash = strrchr(exe, '/');
            if (slash != nullptr) {
                *slash = '\0';
            }
            snprintf(dir, sizeof(dir), "%s", exe);
        } else {
            snprintf(dir, sizeof(dir), ".");
        }
    }
    snprintf(path_, sizeof(path_), "%s/%s-%s-%s.trace", dir, str(ISA), plat, prog);
}

// 首次 record 才建文件（§4.2）：一个 kind 都没开 → 谁也不 record → 没有文件。
bool Tracer::open() {
    if (map_ != nullptr) {
        return true;
    }
    if (path_[0] == '\0') {
        build_path();
    }
    if (path_[0] == '\0') {
        return false;
    }

    const size_t nents = (size_t)TRACE_RING;
    map_size_ = (size_t)kTraceHeaderSize + nents * (size_t)kTraceEntrySize;

    fd_ = ::open(path_, O_RDWR | O_CREAT, 0644);
    if (fd_ < 0) {
        // trace 建不了文件不该影响仿真：关掉自己，接着跑
        fprintf(stderr, "[trace] cannot open %s: %s (trace disabled)\n", path_, strerror(errno));
        path_[0] = '\0';
        return false;
    }
    if (ftruncate(fd_, (off_t)map_size_) != 0) {
        fprintf(stderr, "[trace] ftruncate %s failed: %s (trace disabled)\n", path_, strerror(errno));
        ::close(fd_);
        fd_ = -1;
        path_[0] = '\0';
        return false;
    }

    void *p = mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED) {
        fprintf(stderr, "[trace] mmap %s failed: %s (trace disabled)\n", path_, strerror(errno));
        ::close(fd_);
        fd_ = -1;
        path_[0] = '\0';
        return false;
    }
    map_ = p;

    // header 每次 run 重写（count 归零）+ entry 区清零：文件里只有本次 run 的记录，
    // 语义最清楚（环的容量固定，重跑覆盖上一次的内容）。
    TraceFileHeader *h = hdr();
    memset(h, 0, kTraceHeaderSize);
    memset((char *)map_ + kTraceHeaderSize, 0, map_size_ - kTraceHeaderSize);
    memcpy(h->magic, "SIMTRACE", 9);
    h->version = 1;
    h->entry_size = kTraceEntrySize;
    h->nents = (uint32_t)nents;
    h->kind_mask = kinds_;
    snprintf(h->isa, sizeof(h->isa), "%s", str(ISA));
    snprintf(h->platform, sizeof(h->platform), "%s", str(PLATFORM));
    snprintf(h->prog, sizeof(h->prog), "%s", (prog_[0] != '\0') ? prog_ : "builtin");
    snprintf(h->build_time, sizeof(h->build_time), "%s %s", __DATE__, __TIME__);
    snprintf(h->args, sizeof(h->args), "ring=%u", (unsigned)nents);
    h->count = 0;
    h->next = 0;
    count_ = 0;
    return true;
}

void Tracer::record(const Record &r) {
    if (!wanted_full(r)) {
        // 门控 + 过滤都在这里兜底（调用方一般已按 wanted()/wanted_mem() 提前跳过格式化，§3.4）
        return;
    }
    if (r.text == nullptr) {
        return;
    }
    if (map_ == nullptr && !open()) {
        return;
    }

    TraceFileHeader *h = hdr();
    TraceEntry *e = entry(h->count % h->nents);
    e->kind = r.kind;
    e->pc = r.pc;
    e->inst = r.inst;
    e->len = r.len;
    e->cycle = r.cycle;
    e->inst_nr = r.inst_nr;

    // 定长拷贝：超长在尾部标 '~'（§3.1），无论哪种情况 text 都以 NUL 结尾
    size_t n = 0;
    while (n < kTraceTextMax && r.text[n] != '\0') {
        ++n;
    }
    const bool cut = (n >= kTraceTextMax);
    if (cut) {
        n = kTraceTextMax - 2;
    }
    memcpy(e->text, r.text, n);
    if (cut) {
        e->text[n++] = '~';
    }
    e->text[n] = '\0';

    // 顺序保证（§4.1）：**先写 entry、再更新 count/next**。崩溃最多丢"正在写的那一条"，
    // 不会把半个条目当成有效数据；两个更新都是 8 字节对齐的单次写。
    h->count = h->count + 1;
    h->next = h->count % h->nents;
    count_ = h->count;

    if (r.echo != nullptr) {
        fputs(r.echo, stdout);  // 历史回显：调用方给的字节原样输出（含 ANSI 与换行）
    } else if (to_stdout_) {
        // TRACE_STDOUT=1：M/D/E/F 逐条刷屏（I 行有 echo 时只打 echo，避免同一拍双份）
        fputs(r.text, stdout);
        fputc('\n', stdout);
    }
}

// E（事件）行：各诊断点（difftest mismatch / 看门狗 / 监视点 / BAD TRAP / 致命 MMIO）调用。
void trace_event(Simlator *cpu, uint32_t pc, uint32_t inst, const char *fmt, ...) {
    if (cpu == nullptr) {
        return;  // 引擎还没建好（理论上不会走到：事件都发生在仿真开始之后）
    }
    Tracer &tr = cpu->get_tracer();
    const CPU_Statistic &stat = cpu->get_statistic();
    if (!tr.wanted(TRACE_E, stat.cycle_nr, stat.inst_nr, pc)) {
        return;  // 门控 + 过滤在格式化之前（§3.4）
    }

    char body[112];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    char text[kTraceTextMax];
    snprintf(text, sizeof(text), "E %010" PRIu64 " %010" PRIu64 " %08x %08x %s",
             stat.cycle_nr, stat.inst_nr, pc, inst, body);

    Tracer::Record rcd;
    rcd.kind = TRACE_E;
    rcd.cycle = stat.cycle_nr;
    rcd.inst_nr = stat.inst_nr;   // 事件发生在"当前已退休条数"的口径上（§3.1）
    rcd.pc = pc;
    rcd.inst = inst;
    rcd.text = text;
    tr.record(rcd);
}

void Tracer::dump(FILE *fp) {
    if (map_ == nullptr || dumped_) {
        return;
    }
    TraceFileHeader *h = hdr();
    const uint64_t nents = h->nents;
    if (nents == 0 || h->count == 0) {
        return;
    }
    const uint64_t n = (h->count < nents) ? h->count : nents;
    const uint64_t start = (h->count - n) % nents;  // 最旧的一条

    fprintf(fp, "---- trace (last %" PRIu64 ") ----\n", n);
    for (uint64_t i = 0; i < n; ++i) {
        fprintf(fp, "%s\n", entry((start + i) % nents)->text);
    }
    fprintf(fp, "---- end of trace ----\n");
    fflush(fp);
    dumped_ = true;
}
