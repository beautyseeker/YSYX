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

// 日志打印格式处理
void format_cols_line(char *dst, size_t cap) {
    if (cap < kTraceColsText) {
        return;
    }
    memset(dst, ' ', kTraceColsText);
    auto put = [dst](size_t off, const char *s) {
        for (size_t i = 0; s[i] != '\0' && off + i < (size_t)kTraceColsText - 1; ++i) {
            dst[off + i] = s[i];
        }
    };
    put(kColKind, "#");
    put(kColCycle, "cycle");
    put(kColInstNr, "inst_nr");
    put(kColPc, "pc");
    put(kColInst, "inst");
    put(kColBody, "body");
    put(kColNote, "note");
    dst[kTraceColsText - 1] = '\n';
}

void fputs_trimmed(FILE *fp, const char *s, size_t width) {
    size_t len = width;
    while (len > 0 && s[len - 1] == ' ') {
        --len;
    }
    fprintf(fp, "%.*s\n", (int)len, s);
}

}  // namespace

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

void trace_body_note(char *dst, size_t cap, const char *body, const char *note) {
    if (body == nullptr) body = "";
    if (note == nullptr) note = "";
    if (cap == 0) {
        return;
    }
    if (note[0] == '\0') {
        snprintf(dst, cap, "%s", body);
        return;
    }
    if (body[0] == '\0') {
        snprintf(dst, cap, "%s", note);
        return;
    }
    size_t k = 0;
    for (; body[k] != '\0' && k + 1 < cap; ++k) {
        dst[k] = body[k];
    }
    const size_t pad = (k < (size_t)kTraceBodyWidth) ? ((size_t)kTraceBodyWidth - k) : 1;
    for (size_t i = 0; i < pad && k + 1 < cap; ++i) {
        dst[k++] = ' ';
    }
    for (size_t i = 0; note[i] != '\0' && k + 1 < cap; ++i) {
        dst[k++] = note[i];
    }
    dst[k] = '\0';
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
    if (cfg.to_cycle)   filter_.to_cycle   = *cfg.to_cycle;
    if (cfg.to_inst)    filter_.to_inst    = *cfg.to_inst;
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
    if (filter_.to_cycle != UINT64_MAX) printf(" to_cycle=%" PRIu64, filter_.to_cycle);
    if (filter_.from_inst != 0)  printf(" from_inst=%" PRIu64, filter_.from_inst);
    if (filter_.to_inst != UINT64_MAX) printf(" to_inst=%" PRIu64, filter_.to_inst);
    if (filter_.pc_lo != 0 || filter_.pc_hi != 0xffffffffu) {
        printf(" pc=%08x-%08x", filter_.pc_lo, filter_.pc_hi);
    }
    if (filter_.addr_lo != 0 || filter_.addr_hi != 0xffffffffu) {
        printf(" addr=%08x-%08x", filter_.addr_lo, filter_.addr_hi);
    }
    printf(" stdout=%d dump=%d\n", to_stdout_ ? 1 : 0, dump_on_exit_ ? 1 : 0);
}

// 过滤条件判断
bool Tracer::wanted(uint32_t kind, uint64_t cycle, uint64_t inst_nr, uint32_t pc) const {
    if ((kinds_ & kind) == 0) return false;
    if (cycle < filter_.from_cycle || cycle > filter_.to_cycle) return false;
    if (inst_nr < filter_.from_inst || inst_nr > filter_.to_inst) return false;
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

    // header 每次 run 重写：文件里只有本次 run 的记录（环的容量固定，重跑覆盖上一次的内容）。
    // 它也是**纯文本**（注释行 + 计数行 + 列名行），所以整份文件从头到尾都能 cat/grep/编辑器打开。
    TraceFileHeader *h = hdr();
    char isa_s[16], plat_s[16], prog_s[64], bt_s[32], args_s[64], kinds_s[8];
    snprintf(isa_s, sizeof(isa_s), "%s", str(ISA));
    snprintf(plat_s, sizeof(plat_s), "%s", str(PLATFORM));
    snprintf(prog_s, sizeof(prog_s), "%s", (prog_[0] != '\0') ? prog_ : "builtin");
    snprintf(bt_s, sizeof(bt_s), "%s %s", __DATE__, __TIME__);
    snprintf(args_s, sizeof(args_s), "ring=%u", (unsigned)nents);
    kind_letters(kinds_, kinds_s, sizeof(kinds_s));

    // ① 注释行：人类可读的 run 摘要。宽度钉死（余下补空格、末尾 '\n'），不留 NUL。
    char *head = h->head;
    memset(head, ' ', kTraceHeaderText);
    int hn = snprintf(head, (size_t)kTraceHeaderText - 1,
                      "#SIMTRACE v2 ring=%u kinds=%.5s isa=%.15s plat=%.15s build=%.21s"
                      " prog=%.31s args=%.23s",
                      (unsigned)nents, kinds_s, isa_s, plat_s, bt_s, prog_s, args_s);
    if (hn < 0) {
        hn = 0;
    }
    if ((size_t)hn > (size_t)kTraceHeaderText - 2) {
        hn = (int)kTraceHeaderText - 2;              // 兜底：极端长 prog 只截断，不破坏行结构
    }
    memset(head + hn, ' ', (size_t)kTraceHeaderText - 1 - (size_t)hn);  // 盖掉 snprintf 的 NUL
    head[kTraceHeaderText - 1] = '\n';

    // ② 计数行：定宽十进制（机器可读 + 人可读），最后写 → §4.1 的顺序保证。
    set_stats(h, 0, 0);

    // ③ 列名行：与记录行的列逐字符对齐（§3.1），紧跟计数行、在首条记录之前 —— `head -3`
    //    就能看出每一列是什么；它自身是注释（'#' 在 kind 列），不影响 `grep -c '^I '` 之类的脚本。
    format_cols_line(h->cols, sizeof(h->cols));

    // ④ entry 区：每个槽预置成"空行"（191 空格 + '\n'）。这样**文件里一个 NUL 都没有**
    //    （否则 grep 会把文件判成 binary、编辑器里未用到的尾巴会显示成一片乱码）。
    for (size_t i = 0; i < nents; ++i) {
        TraceEntry *e = entry(i);
        memset(e->line, ' ', kTraceLineWidth);
        e->line[kTraceLineWidth] = '\n';
    }
    count_ = 0;
    return true;
}

// 计数行：两条数字都是定宽 20 位十进制（长度恒定 → 覆盖写不会"越写越短"）。
// 行的 '\n' 钉在字段最后一字节、其余补空格：既是纯文本（无 NUL），又保证下一个
// "视觉行"正好从 entry[0] 开始（否则该行的尾部空格会把首条记录顶出 11 个空格）。
void Tracer::set_stats(TraceFileHeader *h, uint64_t count, uint64_t next) {
    char buf[kTraceHeaderStats];
    snprintf(buf, sizeof(buf) - 1, "count=%020" PRIu64 " next=%020" PRIu64, count, next);
    size_t n = strlen(buf);
    memcpy(h->stats, buf, n);
    memset(h->stats + n, ' ', sizeof(h->stats) - 1 - n);
    h->stats[sizeof(h->stats) - 1] = '\n';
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

    TraceEntry *e = entry(count_ % (uint64_t)TRACE_RING);

    // 拼成"定宽文本行"再一次性拷进槽：超长在尾部标 '~'（§3.1），余下补空格、末尾 '\n'。
    // 任何时刻槽里都是一行完整文本 —— 撕裂最多让这一行内容旧/混，不会出现"半个条目"。
    char line[kTraceEntrySize];
    size_t n = 0;
    while (n < kTraceTextMax && r.text[n] != '\0') {
        ++n;
    }
    const bool cut = (n >= kTraceTextMax);
    if (cut) {
        n = kTraceTextMax - 2;
    }
    memcpy(line, r.text, n);
    if (cut) {
        line[n++] = '~';
    }
    memset(line + n, ' ', kTraceLineWidth - n);
    line[kTraceLineWidth] = '\n';
    memcpy(e->line, line, sizeof(line));

    // 顺序保证（§4.1）：**先写 entry、再更新计数行**。崩溃最多丢"正在写的那一条"。
    count_ += 1;
    set_stats(hdr(), count_, count_ % (uint64_t)TRACE_RING);

    if (!to_stdout_) {
        return;
    }
    if (r.echo != nullptr) {
        fputs(r.echo, stdout);
    } 
    else {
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
    if (count_ == 0) {
        return;
    }
    const uint64_t nents = (uint64_t)TRACE_RING;
    const uint64_t n = (count_ < nents) ? count_ : nents;
    const uint64_t start = (count_ - n) % nents;  // 最旧的一条

    fprintf(fp, "---- trace (last %" PRIu64 ") ----\n", n);
    char cols[kTraceColsText];
    format_cols_line(cols, sizeof(cols));
    fputs_trimmed(fp, cols, kTraceColsWidth);
    for (uint64_t i = 0; i < n; ++i) {
        fputs_trimmed(fp, entry((start + i) % nents)->line, kTraceLineWidth);
    }
    fprintf(fp, "---- end of trace ----\n");
    fflush(fp);
    dumped_ = true;
}
