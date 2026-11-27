// =============================================================================
// SoC.cpp —— SoC 平台（Verilator top = ysyxSoCFull）的 IDut 适配器
// -----------------------------------------------------------------------------
// 归属见 README §2 的 src/platform/（文件名与 Makefile 的 $(PLATFORM) 同名：SoC 大写）。
// 本文件是**唯一**允许写 Verilator 层次化信号路径（DUT_TOP_SIG）与顶层引脚的地方；
// 引擎只经 IDut 访问 DUT。
//
// 内容来自 S2 之前那版 src/platform/SoC.cpp（platform_init/platform_tick 那版）+
// include/Simlator.hpp + src/NPC.cpp 的
// clock_tick/perf/wave 部分，**行为逐行对齐**（nvboard_update 的时机、复位引脚默认值、
// MROM/FLASH 的地址映射与 XIP 语义都不动）。
//
// 与 README §3.1 的偏差 1（tick(n) 取代 tick_platform）与偏差 2（final/wave_*）的
// 落地理由见 include/core/IDut.hpp 头注释。
// =============================================================================
#include "core/IDut.hpp"
#include "dut_top.h"    // ysyxSoCFull 的 Verilator 头（Makefile -DTOP_HEADER 注入）
#include "common.h"     // Log / Assert / RESET_VECTOR
#include "nvboard.h"
#include "verilated.h"
#if SIM_WAVE
#include "verilated_fst_c.h"
#endif
#include <cstdio>
#include <cstring>
#include <algorithm>

// ysyxSoC MROM：0x20000000，大小 4KB；内容由 load_mrom(.bin) 填入，DPI mrom_read 读出
constexpr uint32_t MROM_BASE = 0x20000000;
constexpr size_t   MROM_SIZE = 0x1000;
static uint8_t mrom[MROM_SIZE];

constexpr uint32_t FLASH_BASE = 0x30000000;
constexpr size_t   FLASH_SIZE = 0x10000000;
static uint8_t flash[FLASH_SIZE];

bool in_mrom(paddr_t addr) {
    return addr >= MROM_BASE && addr < MROM_BASE + MROM_SIZE;
}

static long load_file(const char *path, uint8_t *buf, size_t cap, const char *what) {
    FILE *fp = fopen(path, "rb");
    Assert(fp, "Can not open %s image '%s'", what, path);

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    long n = std::min<long>(size, (long)cap);
    Assert(fread(buf, 1, n, fp) == (size_t)n, "fread %s failed", what);
    fclose(fp);
    return n;
}

/** 把 char-test.bin 装入 mrom[]；超出 4KB 截断。path==nullptr 则清零。
 *  （S2 搬运时无调用者：今天镜像只走 FLASH，这里保留 MROM 装载能力） */
long load_mrom(const char *path) {
    memset(mrom, 0, sizeof(mrom));
    if (path == nullptr) {
        Log("MROM: no image, filled with zeros");
        return 0;
    }
    long n = load_file(path, mrom, MROM_SIZE, "MROM");
    Log("MROM loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
        path, n, MROM_BASE, MROM_BASE + (uint32_t)n);
    return n;
}

long load_flash(const char *path) {
    memset(flash, 0, sizeof(flash));
    if (path == nullptr) {
        Log("flash: no image, filled with zeros");
        return 0;
    }
    long n = load_file(path, flash, FLASH_SIZE, "flash");
    Log("flash loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
        path, n, FLASH_BASE, FLASH_BASE + (uint32_t)n);
    return n;
}

// 引脚绑定代码由 nvboard 的 auto_pin_bind.py 生成（Makefile 的 AUTO_BIND）
void nvboard_bind_all_pins(TOP_NAME *top);

namespace {

class DutSoC : public IDut {
public:
    DutSoC(int argc, char **argv) {
        Verilated::commandArgs(argc, argv);  // 见 npc 适配器的同名注释
        top_ = new DutTop;
        // 板级初始化（S2 前是 platform_init）：绑定引脚 + 起 nvboard
        nvboard_bind_all_pins(top_);
        nvboard_init();
    }

    // ---- 采样（只读，不推进时钟）----
    void sample(CoreSnapshot &s) override {
        s.pc       = DUT_TOP_SIG(top_->rootp, PC_current);
        s.next_pc  = DUT_TOP_SIG(top_->rootp, PC_next);
        s.inst     = DUT_TOP_SIG(top_->rootp, instruction);
        s.fire     = DUT_TOP_SIG(top_->rootp, fire);
        // SoC 顶层与 CPU 之间有复位同步链，必须采 CPU 实际收到的复位。
        s.in_reset = !DUT_TOP_SIG(top_->rootp, rst_n);
    }

    void sample_regs(CoreSnapshot &s) override {
        for (int i = 0; i < kNrGpr; ++i) {
            s.gpr[i] = DUT_GPR(top_->rootp)[i];
        }
    }

    // ---- 时钟 ----
    void tick(uint64_t n) override {
        for (uint64_t i = 0; i < n; ++i) {
            top_->clock = 1; top_->eval();
            dump();
            top_->clock = 0; top_->eval();
            nvboard_update();   // 每拍副动作（S2 前是 platform_tick）
            dump();
            wave_slice_step();  // T4：够片长就换下一片 VCD（slice=0 时是一次判空）
        }
    }

    // ---- 复位时序 ----
    void reset_sequence(const ResetPins &pins, uint64_t hold) override {
        top_->reset = 1;
        tick(hold);
        // 复位保持期间给板级输入引脚赋确定值（默认值 = ResetPins 的成员初值）
        top_->externalPins_gpio_in  = pins.gpio_in;
        top_->externalPins_ps2_clk  = pins.ps2_clk;
        top_->externalPins_ps2_data = pins.ps2_data;
        top_->externalPins_uart_rx  = pins.uart_rx;
        top_->reset = 0;
        // 与 npc 相同：释放复位后只求值，首个非复位沿交给引擎统计。
        top_->eval();
    }

    // ---- 镜像装载 ----
    // 程序放在 FLASH@0x30000000，由 bootloader 搬运；不写入 guest_to_host(RESET_VECTOR)。
    // 需要裸 .bin
    long load_image(const std::string &path) override {
        return load_flash(path.c_str());
    }

    // ---- 生命周期 ----
    void final() override { top_->final(); }

    // ---- 性能计数器（P0；见 docs/Perf_design.md §5.1）----
    // 层次化路径只允许出现在本文件；perf_flat 是 RTL 的"扁平数值 ABI"（含 2 字自描述头）
    size_t perf_count() const override {
#if SIM_PERF
        const auto &a = DUT_TOP_SIG(top_->rootp, perf_flat);
        return sizeof(a) / sizeof(a[0]);  // 兼容 Verilator 5.020 的 VlUnpacked
#else
        return 0;   // PERF=0 的构建里 RTL 没有 perf_flat：报告安静降级
#endif
    }

    void read_perf(uint64_t *out) const override {
#if SIM_PERF
        auto &a = DUT_TOP_SIG(top_->rootp, perf_flat);
        for (size_t i = 0; i < perf_count(); ++i) {
            out[i] = static_cast<uint64_t>(a[i]);
        }
#else
        (void)out;
#endif
    }

    // 波形（T4，Trace_guide.md §6）：与 npc 适配器同一份实现（分片只在适配器里做，引擎不碰 VCD 类型）
    void wave_on(const char *path, uint64_t slice_cycles, int keep) override {
#if SIM_WAVE
        slice_cycles_ = slice_cycles;
        keep_ = (keep > 0) ? keep : 1;
        Verilated::traceEverOn(true);
        if (slice_cycles_ == 0) {
            open_wave(path);   // 单文件
            return;
        }
        snprintf(vcd_stem_, sizeof(vcd_stem_), "%s", path);
        char *dot = strrchr(vcd_stem_, '.');
        if (dot != nullptr) {
            *dot = '\0';
        }
        char first[576];
        snprintf(first, sizeof(first), "%s_cat%04d.fst", vcd_stem_, 0);
        open_wave(first);
        slice_idx_ = 0;
#else
        (void)path;          // SIM_WAVE=0：空实现
        (void)slice_cycles;
        (void)keep;
#endif
    }

    void wave_off() override {
#if SIM_WAVE
        if (tfp_ != nullptr) {
            tfp_->close();
            delete tfp_;
            tfp_ = nullptr;
        }
#endif
    }

private:
    void dump() {
#if SIM_WAVE
        if (tfp_ != nullptr) {
            tfp_->dump(vcd_time_);
        }
        vcd_time_++;
#endif
    }

    // 每拍调一次：片满才换文件。FST 没有 openNext，关掉后新建一个 trace 对象再 open。
    // open() 会置 fullDump，下一拍 dump 把全部初值写入新片，GTKWave 可以单独打开。
    void wave_slice_step() {
#if SIM_WAVE
        if (tfp_ == nullptr || slice_cycles_ == 0) {
            return;
        }
        if (++slice_cycle_ < slice_cycles_) {
            return;
        }
        slice_cycle_ = 0;
        ++slice_idx_;
        char next[576];
        snprintf(next, sizeof(next), "%s_cat%04d.fst", vcd_stem_, slice_idx_);
        open_wave(next);
        if (slice_idx_ >= keep_) {
            char old[576];
            snprintf(old, sizeof(old), "%s_cat%04d.fst", vcd_stem_, slice_idx_ - keep_);
            std::remove(old);
        }
#endif
    }

    // trace() 必须在 open() 之前：open() 里的 traceInit 要用这一次注册的回调建符号表。
    void open_wave(const char *path) {
#if SIM_WAVE
        if (tfp_ != nullptr) {
            tfp_->close();
            delete tfp_;
        }
        tfp_ = new VerilatedFstC;
        top_->trace(tfp_, 99);
        tfp_->open(path);
#else
        (void)path;
#endif
    }

    DutTop *top_ = nullptr;  // 故意不释放（与 S2 前一致：进程退出即回收）
#if SIM_WAVE
    VerilatedFstC *tfp_ = nullptr;
    uint64_t vcd_time_ = 0;
    uint64_t slice_cycles_ = 0;   // WAVE_SLICE=（0 = 不分片）
    uint64_t slice_cycle_ = 0;    // 本片已经录了多少拍
    int      slice_idx_ = 0;      // 当前片序号（_catNNNN 的 NNNN）
    int      keep_ = 4;           // WAVE_KEEP=
    char     vcd_stem_[512];      // 分片名去掉扩展名的前缀
#endif
};

}  // namespace

std::unique_ptr<IDut> dut_create(int argc, char **argv) {
    return std::unique_ptr<IDut>(new DutSoC(argc, argv));
}

// -----------------------------------------------------------------------------
// DPI 外壳（C ABI，链接期按名字绑定）：SoC 外设存储的读口。留在板级实现里
// （core 不解码 MROM/FLASH 地址），因此不进 DutHooks 钩子表。
// -----------------------------------------------------------------------------
extern "C" {
    // flash_read不同于mrom_read,它传入的addr是24位的flash索引，而非真正的总线地址
    void flash_read(int32_t addr, int32_t *data) {
        uint32_t off = ((uint32_t)addr) & ~3u;
        Assert(off + 3 < FLASH_SIZE, "flash_read bad addr 0x%08x", (uint32_t)addr);
        memcpy(data, &flash[off], sizeof(int32_t));
    }

    // 由于memcpy一次复制4字节，传入地址需要按「字对齐地址」返回整个字（小端）。
    void mrom_read(int32_t addr, int32_t *data) {
        uint32_t off = ((uint32_t)addr - MROM_BASE) & ~3u;
        Assert(off + 3 < MROM_SIZE, "mrom_read bad addr 0x%08x", (uint32_t)addr);
        memcpy(data, &mrom[off], sizeof(int32_t));
    }
}
