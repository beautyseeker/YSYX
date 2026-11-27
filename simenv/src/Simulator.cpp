#include "Simlator.hpp"
#include "dpi_c.h"
#include "monitor.h"
#include "isa.h"
#include <cstring>
#include <cstdlib>
#include <csignal>
#include <unistd.h>

// 推进时钟期间收到信号只置标志，由 execute 在两拍之间收尾，避免在 eval 中途读计数器
static volatile sig_atomic_t sim_signal = 0;
static volatile sig_atomic_t sim_in_execute = 0;

static void sim_signal_handler(int sig) {
    if (sim_in_execute && !sim_signal) {
        sim_signal = sig;
        return;
    }
    // 停在 sdb 提示符，或连按两次 Ctrl+C：直接退出，由 atexit 打印性能报告
    exit(128 + sig);
}

static void sim_atexit_report() {
    auto *sim = Simlator::try_instance();
    if (sim != nullptr) {
        sim->perf_report();
        sim->close_wave();
    }
}

void Simlator::perf_report() {
    if (finalized) return;
    finalized = true;
#if SIM_PERF
    // 采一次 → 一处或多处打印（文件和/或 stdout）。不再用 dup2 重定向 fd 1：$display 才需要，
    // fprintf(FILE*) 不需要（删掉的正是这一套，见 docs/Perf_design.md §5.5）。
    perf.capture();
    const char *path = std::getenv("PERF_FILE");
    FILE *fp = (path && path[0]) ? fopen(path, "w") : nullptr;
    if (fp != nullptr) {
        perf.report(fp);
        fclose(fp);
        // P0 保真：旧实现在 dup2 下把报告同时留在 stdout（再回抄文件内容），这里照旧
        perf.report(stdout);
        printf("perf report saved to %s\n", path);
    } else {
        perf.report(stdout);
    }
    // P1.2：JSON 与文本同源（同一份 checks_，见 §6.2）；落盘 <PERF_FILE>.json，无 PERF_FILE 时走 stdout
    if (config.perf().json) {
        const std::string jpath = (path && path[0]) ? std::string(path) + ".json" : std::string();
        FILE *jf = jpath.empty() ? stdout : fopen(jpath.c_str(), "w");
        if (jf == nullptr) {
            Log("perf: cannot write JSON to %s", jpath.c_str());
        } else {
            perf.dump_json(jf, config.img_name().c_str());
            if (jf != stdout) {
                fclose(jf);
                printf("perf json saved to %s\n", jpath.c_str());
            }
        }
    }
    if (!perf.checks_ok()) {   // P1.4：默认只告警（交互式调试不该被非 0 退出打断），退出码见 perf_exit_code()
        Log("perf consistency check FAILED, see the report above");
    }
#endif
    dut->final();   // P1 决定保留：两平台 RTL 的 final 块计数为 0（grep 实测）→ 空调用；删它要动 IDut，收益 0（Perf_design.md §13 决策 3）
    report_trace_at_exit();
}

// P1.4：只有显式 PERF_CHECK_EXIT=1 才让恒等式失败影响退出码（正常路径由 sim_main 取这个值返回）
int Simlator::perf_exit_code() const {
    return (config.perf().check_exit && !perf.checks_ok()) ? 1 : 0;
}

void Simlator::report_trace_at_exit() {
    if (tracer.dump_on_exit()) {
        tracer.dump();
    }
}

void Simlator::close_wave() {
#if SIM_WAVE
    if (wave_opened) {
        dut->wave_off();
        wave_opened = false;
        const TraceConfig &tc = config.m_trace_cfg();
        if (tc.wave_slice > 0) {
            // 分片模式（T4）：给出命名模式与保留片数 —— 具体路径带 _catNNNN，逐个列没意义
            std::string stem = config.vcd_file();
            const size_t dot = stem.rfind('.');
            if (dot != std::string::npos && dot > 0) {
                stem.erase(dot);
            }
            printf("waveform slices saved to %s_catNNNN.fst (every %lu cycles, last %d kept)\n",
                   stem.c_str(), (unsigned long)tc.wave_slice, tc.wave_keep);
        } else {
            printf("waveform saved to %s\n", config.vcd_file().c_str());
        }
    }
#endif
}

#if SIM_RVE
const char *rv32_reg_name[] = {
  "$0", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
  "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5"
};
#else
const char *rv32_reg_name[] = {
  "$0", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
  "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
  "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
  "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
};
#endif

// 单例（S4 收敛）：定义与访问器都在这里，构造/析构维护它
Simlator *Simlator::s_instance = nullptr;

Simlator &Simlator::get_instance() {
    // 只有"必须有引擎"的调用点走这里：没有就是装配顺序错了，早失败好过解引用空指针
    Assert(s_instance != nullptr, "Simulator instance is not initialized!");
    return *s_instance;
}

// -----------------------------------------------------------------------------
// DPI 钩子（core 侧实现）：src/memory/pmem.cpp 的 extern "C" 外壳只做转投，这里决定策略
// （打印 trap 状态、置仿真状态、退出）。ctx 就是本对象，见 DutHooks（core/IDut.hpp）。
// -----------------------------------------------------------------------------
static void hook_fatal_trap(void *ctx, paddr_t addr, paddr_t mapped_addr) {
    auto sim = static_cast<Simlator*>(ctx);
    // 这两个钩子是在 RTL 的**译码组合逻辑**里被调用的（IDU/LSU 的 DPI），宿主"每拍快照"
    // 此刻会差一条指令；先刷一次活信号，E 行的 pc/inst 才是触发点的真值（T2）
    sim->sample_now();
    print_trap_state(sim, -1);
    printf("%s Memory access error at address: 0x%08x, mapped address: 0x%08x\n",
             sim->get_img_name(), (uint32_t)addr, (uint32_t)mapped_addr);
    sim->set_state(SimState::ABORT);
    exit(-1);
}

static void hook_ebreak_exit(void *ctx) {
    auto sim = static_cast<Simlator*>(ctx);
    sim->handle_ebreak();
}

void Simlator::handle_ebreak() {
    // DPI 发生在 eval 中途。此时读 perf_flat/调用 final 会漏掉当前沿的 NBA 更新。
    sample_now();
    npc_state.halt_ret = get_gpr(10);
    pending_ebreak = true;
    sim_state = END;
}

Simlator::Simlator(std::unique_ptr<IDut> DUT) :
    sim_state(STOP), dut(std::move(DUT)) {
    Assert(s_instance == nullptr, "only one Simlator instance is allowed");
    statistic.reset();
    DutHooks hooks;
    hooks.ctx = this;
    hooks.fatal_trap = hook_fatal_trap;
    hooks.ebreak_exit = hook_ebreak_exit;
    dut_hooks_install(hooks);
    s_instance = this;
}

Simlator::~Simlator() {
    close_wave();
    dut_hooks_install(DutHooks());   // 钩子里存着 this，先解绑再析构
    s_instance = nullptr;            // 值成员与 unique_ptr 由编译器回收，不再手工 delete
}

// 时钟翻转与波形 dump 都在适配器里（IDut::tick）；VCD 时间戳由适配器自己逐半沿递增
void Simlator::clock_tick(uint64_t n) {
    dut->tick(n);
}

void Simlator::init(int argc, char **argv) {
    config.parse(argc, argv);
    tracer.set_prog(config.img_name().c_str());
    tracer.configure(config.m_trace_cfg());
#if SIM_WAVE
    // 波形分片的参数也来自命令行（WAVE_SLICE=/WAVE_KEEP=）；Verilator 的 VCD API 在适配器里
    dut->wave_on(config.vcd_file().c_str(), config.m_trace_cfg().wave_slice,
                 config.m_trace_cfg().wave_keep);
    wave_opened = true;
#endif
    // 装配每拍观察者（S3）：运行期配置刚解析完，看门狗阈值可取；工厂按编译期开关决定
    // 返回对象还是 nullptr（见 src/core/observers.cpp）
    attach_observers();
    // 不在这里 reset：等 init_monitor→load_image 装好镜像后再复位
    init_dut_state();
    perf.bind(*dut);    // 记下 RTL 侧的 perf_flat 长度；0 = 该构建没编 perf（见 docs/Perf_design.md §5.4）
    perf.configure(config.perf());   // 运行期开关（PERF_JSON/DETAIL/SNAP/CHECK_EXIT）只影响呈现
    // 板级初始化（SoC: nvboard_bind_all_pins + nvboard_init）已在 dut_create() 里做完；
    // SDL_Init 会接管 SIGINT/SIGTERM，所以自己的信号处理函数仍必须在那之后安装
    std::signal(SIGINT, sim_signal_handler);
    std::signal(SIGTERM, sim_signal_handler);
    std::atexit(sim_atexit_report);
}

bool Simlator::load_rom(const char* rom_path) {
    (void)rom_path;
    return true;
}

bool Simlator::load_ram(const char* ram_path) {
    (void)ram_path;
    return true;
}

// S3：execute() 只剩「循环 + 单拍」——原先写在循环里的三段功能开关（difftest / 监视点 /
// ITRACE）与看门狗判定已迁成观察者（接口 core/Observer.hpp，装配 src/core/observers.cpp）。
void Simlator::execute(uint64_t n) {
    sim_in_execute = 1;
    for (uint64_t i = 0; i < n && sim_state == RUNNING && !sim_signal; ++i) {
        step();  // 采样 → 推进时钟 → 通知观察者
    }
    sim_in_execute = 0;
    if (pending_ebreak) {
        pending_ebreak = false;
        print_trap_state(this, (int)npc_state.halt_ret);
    }
    if (sim_signal) {
        perf_report();
        printf("\nSimulation interrupted by signal %d at PC=0x%08x after [%lu] inst [%lu] cycles\n",
               (int)sim_signal, get_pc(), statistic.inst_nr, statistic.cycle_nr);
        exit(128 + sim_signal);
    }
}

void Simlator::step() {
    // 沿前：提交信息（fire 在提交沿之前为高，本拍上升沿才写回 GPR / 更新 PC）
    dut->sample(snap_commit);
    const bool retire = !snap_commit.in_reset && snap_commit.fire;

    clock_tick(1);              // 沿：clk 翻转 + 每拍副动作 + 波形 dump
    if (!snap_commit.in_reset) {
        statistic.cycle_nr++;
    }
    if (retire) {
        statistic.inst_nr++;
    }

    // 沿后：新的核状态（看门狗报告与 npc_state 用；gpr 不在这里采，见 get_gpr/update_dut_state）
    dut->sample(snap);

    for (auto &obs : observers) {
        obs->on_cycle(snap_commit, snap);
    }
    if (retire) {
        for (auto &obs : observers) {
            obs->on_commit(snap_commit);
        }
    }

    npc_state.current_pc = snap.pc;
    npc_state.next_pc = snap.next_pc;
}


// 观察者钩子的转发
void Simlator::init_observers() {
    for (auto &obs : observers) {
        obs->on_init();
    }
}

void Simlator::report_diagnostics() {
    tracer.dump();
    for (auto &obs : observers) {
        obs->on_report();
    }
}


extern uint64_t get_time_internal();
bool Simlator::reset() {
    sim_state = RUNNING;
    pending_ebreak = false;
    // 复位时序（保持拍数 + 引脚默认值）由适配器实现：两个平台的顶层都是 clock + 高有效 reset
    dut->reset_sequence();
    statistic.reset();
    perf.reset();       // 性能快照随之重来（P1 的 ROI 快照用）
    // 观察者的"随仿真重来"状态在这里归零（如看门狗的连续无退休拍数；S3 前是 idle_cycles）
    for (auto &obs : observers) {
        obs->on_reset();
    }
    statistic.boot_time = get_time_internal();
    return true;
}

void Simlator::run() {
    if (sim_state == RUNNING) {
        execute(-1);
    }
}

word_t Simlator::get_gpr(int idx) const {
    if (idx < 0 || idx >= NR_GPR) {
        printf("Invalid GPR index: %d\n", idx);
        return 0xdeadbeef;
    }
    dut->sample_regs(snap);     // 寄存器堆只在需要时采（边沿之后）
    return snap.gpr[idx];
}

word_t Simlator::get_gpr(const char *name) const {
    for (int i = 0; i < NR_GPR; i++) {
        if (strcmp(name, rv32_reg_name[i]) == 0) {
            return get_gpr(i);
        }
    }
    if (strcmp(name, "pc") == 0) {
        return get_pc();
    }
    printf("Invalid register name: %s\n", name);
    return 0xdeadbeef;
}

void Simlator::init_dut_state() {
    dut_data = DUT_data{};      // S4：值成员整体清零（原来是 memset 裸指针，DUT_data 是 POD）
    update_dut_state();
}

void Simlator::update_dut_state() {
    dut->sample(snap);
    dut->sample_regs(snap);
    for (int i = 0; i < NR_GPR; i++) {
        dut_data.gpr[i] = snap.gpr[i];
    }
    dut_data.pc = snap.pc;
}

void Simlator::init_NPC_state() {
    npc_state.state = sim_state;
    dut->sample(snap);
    npc_state.current_pc = snap.pc;
    npc_state.next_pc = snap.next_pc;
}

word_t Simlator::mem_read(vaddr_t addr, int len) {
    return vaddr_read(addr, len);
}

void Simlator::mem_write(vaddr_t addr, int len, word_t data) {
    extern void vaddr_write(vaddr_t addr, int len, word_t data);
    vaddr_write(addr, len, data);
}

word_t isa_reg_str2val(const char* name, bool *success) {
    auto *sim = Simlator::try_instance();
    if (sim == nullptr) {
        printf("Simulator instance is not initialized!");
        *success = false;
        return 0xdeadbeef;
    }
    *success = true;
    uint32_t val = sim->get_gpr(name);
    if (val == 0xdeadbeef) {
        *success = false;
    }
    return val;
}

void isa_reg_display() {
    auto *sim = Simlator::try_instance();
    if (sim == nullptr) {
        printf("Simulator instance is not initialized!");
        return;
    }
    printf("\n------------------------- Register Dump -------------------------\n");
    for (int i = 0; i < NR_GPR; i++) {
        printf("%-4s= 0x%08x  ", rv32_reg_name[i], sim->get_gpr(i));
        if ((i + 1) % 8 == 0) {
            printf("\n");
        }
    }
    printf("-----------------------------------------------------------------\n");
}

extern "C" {
    const char* get_img_path() {
        auto *sim = Simlator::try_instance();
        if (sim == nullptr) {
            printf("Simulator instance is not initialized!");
            return nullptr;
        }
        const char *img_path = sim->get_img_path();
        printf("Current loaded image: %s\n", img_path);
        return img_path;
    }
}
