// =============================================================================
// npc.cpp —— npc 平台（Verilator top = TopNPC）的 IDut 适配器
// =============================================================================
#include "core/IDut.hpp"
#include "dut_top.h"    // TopNPC 的 Verilator 头（Makefile -DTOP_HEADER 注入）
#include "common.h"     // Log / Assert / RESET_VECTOR
#include "Simlator.hpp" // trace 的引擎访问（Tracer / statistic）
#include "monitor.h"    // mtrace_mem_read/write（M 行，T2）
#include "verilated.h"
#if SIM_WAVE
#include "verilated_fst_c.h"
#endif
#include <cstdio>
#include <cstring>

// core 内存（src/memory/pmem.cpp）：npc 的 RAM 就是主机侧 pmem，RTL 经 DPI 访问同一份
extern uint8_t* guest_to_host(paddr_t paddr);
extern bool in_pmem(paddr_t addr);

static DutTop *g_top = nullptr;

namespace {

class DutNpc : public IDut {
public:
    DutNpc(int argc, char **argv) {
        Verilated::commandArgs(argc, argv);
        top_ = new DutTop;
        g_top = top_;
    }

    // DPI 时刻的活信号（层次化引用只允许出现在平台适配器里，红线 1）
    static uint32_t live_pc() { return DUT_TOP_SIG(g_top->rootp, PC_current); }
    static uint32_t live_inst() { return DUT_TOP_SIG(g_top->rootp, instruction); }

    // ---- 采样（只读，不推进时钟）----
    void sample(CoreSnapshot &s) override {
        s.pc       = DUT_TOP_SIG(top_->rootp, PC_current);
        s.next_pc  = DUT_TOP_SIG(top_->rootp, PC_next);
        s.inst     = DUT_TOP_SIG(top_->rootp, instruction);
        s.fire     = DUT_TOP_SIG(top_->rootp, fire);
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
            // npc 顶层没有板级外设，每拍无副动作（SoC 适配器在这里 nvboard_update()）
            dump();
            wave_slice_step();   // T4：够片长就换下一片 VCD（slice=0 时是一次判空）
        }
    }

    // ---- 复位时序 ----
    void reset_sequence(const ResetPins &pins, uint64_t hold) override {
        (void)pins;  // npc 顶层没有 gpio/ps2/uart_rx 引脚（只有 SoC 有，见 src/platform/SoC.cpp）
        top_->reset = 1;
        tick(hold);
        top_->reset = 0;
        // 不在引擎开始记账之前偷偷执行指令；首个非复位沿由 step() 推进。
        top_->eval();
    }

    // ---- 镜像装载 ----
    // 程序直接装入 pmem@RESET_VECTOR，RTL 的 RAM 与 sdb / DiffTest 共用同一份存储
    long load_image(const std::string &path) override {
        FILE *fp = fopen(path.c_str(), "rb");
        Assert(fp, "Can not open image '%s'", path.c_str());

        fseek(fp, 0, SEEK_END);
        long size = ftell(fp);
        fseek(fp, 0, SEEK_SET);

        Assert(in_pmem(RESET_VECTOR) && in_pmem(RESET_VECTOR + size - 1),
               "image '%s' (%ld bytes) does not fit in pmem", path.c_str(), size);
        Assert(fread(guest_to_host(RESET_VECTOR), 1, size, fp) == (size_t)size, "fread image failed");
        fclose(fp);

        Log("image loaded from %s, %ld bytes -> [0x%08x, 0x%08x)",
            path.c_str(), size, (uint32_t)RESET_VECTOR, (uint32_t)(RESET_VECTOR + size));
        return size;
    }

    // ---- 生命周期 ----
    void final() override { top_->final(); }

    // ---- 性能计数器（P0；见 docs/Perf_design.md §5.1）----
    // 层次化路径只允许出现在本文件；perf_flat 是 RTL 的"扁平数值 ABI"（含 2 字自描述头）
    size_t perf_count() const override {
#if SIM_PERF
        const auto &a = DUT_TOP_SIG(top_->rootp, perf_flat);
        return sizeof(a) / sizeof(a[0]);  // VlUnpacked 在 Verilator 5.020 尚无 size()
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

    void wave_on(const char *path, uint64_t slice_cycles, int keep) override {
#if SIM_WAVE
        slice_cycles_ = slice_cycles;
        keep_ = (keep > 0) ? keep : 1;
        Verilated::traceEverOn(true);
        if (slice_cycles_ == 0) {
            open_wave(path);   // 单文件，名字就是 VCD= 给的那个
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
    // 每个半沿 dump 一次，时间戳逐半沿递增（与 S2 前的 statistic->sim_tick 语义一致）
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
        if (slice_idx_ >= keep_) {          // 只保留最近 keep_ 片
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
    return std::unique_ptr<IDut>(new DutNpc(argc, argv));
}

extern "C" {
    int npc_pmem_read(int raddr) {
        uint32_t addr = (uint32_t)raddr & ~3u;
        int ret = *(int32_t *)guest_to_host(addr);
        const uint32_t pc = DutNpc::live_pc();
        if (addr != pc) {
            mtrace_mem_read(addr, (uint32_t)ret, pc, DutNpc::live_inst());
        }
        return ret;
    }

    void npc_pmem_write(int waddr, int wdata, char wmask) {
        uint8_t *p = guest_to_host((uint32_t)waddr & ~3u);
        for (int i = 0; i < 4; i++) {
            if ((wmask >> i) & 1) p[i] = (uint8_t)((uint32_t)wdata >> (8 * i));
        }
        // 写只有 LSU 会发（IFU 从不写总线）→ 直接记 M 行
        mtrace_mem_write((uint32_t)waddr & ~3u, (uint32_t)wdata, (uint32_t)wmask & 0xfu,
                         DutNpc::live_pc(), DutNpc::live_inst());
    }
}
