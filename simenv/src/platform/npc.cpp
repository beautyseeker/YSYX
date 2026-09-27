// =============================================================================
// npc.cpp —— npc 平台（Verilator top = TopMiniRV）的 IDut 适配器
// -----------------------------------------------------------------------------
// 归属见 README §2 的 src/platform/。本文件是**唯一**允许写 Verilator 层次化信号路径
// （DUT_CPU_SIG）与顶层引脚（top->clock / top->reset）的地方；引擎只经 IDut 访问 DUT。
//
// 内容来自 S2 之前那版 src/platform/npc.cpp（platform_init/platform_tick 那版）+
// include/Simlator.hpp + src/NPC.cpp 的
// clock_tick/perf/wave 部分，**行为逐行对齐**：信号名、时钟沿顺序、波形 dump 时机、
// DPI 语义都不动（两处纯搬运的说明见文件末尾）。
//
// 与 README §3.1 的偏差 1（tick(n) 取代 tick_platform）与偏差 2（final/wave_*）的
// 落地理由见 include/core/IDut.hpp 头注释。
// =============================================================================
#include "core/IDut.hpp"
#include "dut_top.h"    // TopMiniRV 的 Verilator 头（Makefile -DTOP_HEADER 注入）
#include "common.h"     // Log / Assert / RESET_VECTOR
#include "verilated.h"
#if SIM_WAVE
#include "verilated_vcd_c.h"
#endif
#include <cstdio>

// core 内存（src/memory/pmem.cpp）：npc 的 RAM 就是主机侧 pmem，RTL 经 DPI 访问同一份
extern uint8_t* guest_to_host(paddr_t paddr);
extern bool in_pmem(paddr_t addr);

namespace {

class DutNpc : public IDut {
public:
    DutNpc(int argc, char **argv) {
        // RTL 的 $value$plusargs（如 +mem_latency=）/ --trace 由 verilator 的运行时解析，
        // 必须在**构造顶层之前**调用（保持 S2 前 sim_main.cpp 的顺序）
        Verilated::commandArgs(argc, argv);
        top_ = new DutTop;
    }

    // ---- 采样（只读，不推进时钟）----
    void sample(CoreSnapshot &s) override {
        s.pc       = DUT_CPU_SIG(top_->rootp, PC_current);
        s.next_pc  = DUT_CPU_SIG(top_->rootp, PC_next);
        s.inst     = DUT_CPU_SIG(top_->rootp, instruction);
        s.fire     = DUT_CPU_SIG(top_->rootp, fire);
        s.in_reset = top_->reset != 0;
    }

    void sample_regs(CoreSnapshot &s) override {
        for (int i = 0; i < kNrGpr; ++i) {
            s.gpr[i] = DUT_CPU_SIG(top_->rootp, gpr)[i];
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
        }
    }

    // ---- 复位时序 ----
    void reset_sequence(const ResetPins &pins, uint64_t hold) override {
        (void)pins;  // npc 顶层没有 gpio/ps2/uart_rx 引脚（只有 SoC 有，见 src/platform/SoC.cpp）
        top_->reset = 1;
        tick(hold);
        top_->reset = 0;
        tick(hold);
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

    void wave_on(const char *path) override {
#if SIM_WAVE
        Verilated::traceEverOn(true);
        tfp_ = new VerilatedVcdC;
        top_->trace(tfp_, 99);
        tfp_->open(path);
#else
        (void)path;  // SIM_WAVE=0：空实现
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

    DutTop *top_ = nullptr;  // 故意不释放（与 S2 前一致：进程退出即回收）
#if SIM_WAVE
    VerilatedVcdC *tfp_ = nullptr;
    uint64_t vcd_time_ = 0;
#endif
};

}  // namespace

IDut *dut_create(int argc, char **argv) {
    return new DutNpc(argc, argv);
}

// -----------------------------------------------------------------------------
// DPI 外壳（Verilator DPI-C 是 C ABI，符号名必须在链接期存在，不能运行时注册）：
// RTL 的 RAM 读写直达 core 的 pmem —— 普通函数调用，不经引擎、不需要钩子表
// （IDut.hpp 的偏差 4）。
// -----------------------------------------------------------------------------
extern "C" {
    int npc_pmem_read(int raddr) {
        uint32_t addr = (uint32_t)raddr & ~3u;
        return *(int32_t *)guest_to_host(addr);
    }

    void npc_pmem_write(int waddr, int wdata, char wmask) {
        uint8_t *p = guest_to_host((uint32_t)waddr & ~3u);
        for (int i = 0; i < 4; i++) {
            if ((wmask >> i) & 1) p[i] = (uint8_t)((uint32_t)wdata >> (8 * i));
        }
    }
}
