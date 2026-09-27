#include "Simlator.hpp"
#include "npc.h"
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
    if (Simlator::instance) {
        Simlator::instance->perf_report();
        Simlator::instance->close_wave();
    }
}

void Simlator::perf_report() {
    if (finalized) return;
    finalized = true;
#if SIM_PERF
    const char *path = std::getenv("PERF_FILE");
    FILE *fp = (path && path[0]) ? fopen(path, "w+") : nullptr;
    if (fp == nullptr) {
        dut->final();
        return;
    }
    // $display 直接写 stdout，final 期间把 fd 1 指向文件，结束后再回显到终端
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    dup2(fileno(fp), STDOUT_FILENO);
    dut->final();
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);

    rewind(fp);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) fwrite(buf, 1, n, stdout);
    fclose(fp);
    printf("perf report saved to %s\n", path);
#else
    dut->final();
#endif
}

void Simlator::close_wave() {
#if SIM_WAVE
    if (wave_opened) {
        dut->wave_off();
        wave_opened = false;
        printf("waveform saved to %s\n", config->vcd_path.c_str());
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

Simlator* Simlator::instance = nullptr;

// -----------------------------------------------------------------------------
// DPI 钩子（core 侧实现）：src/memory/pmem.cpp 的 extern "C" 外壳只做转投，这里决定策略
// （打印 trap 状态、置仿真状态、退出）。ctx 就是本对象，见 DutHooks（core/IDut.hpp）。
// -----------------------------------------------------------------------------
static void hook_fatal_trap(void *ctx, paddr_t addr, paddr_t mapped_addr) {
    auto cpu = static_cast<Simlator*>(ctx);
    print_trap_state(cpu, -1);
    SIMERROR("%s Memory access error at address: 0x%08x, mapped address: 0x%08x\n",
             cpu->get_img_name(), (uint32_t)addr, (uint32_t)mapped_addr);
    cpu->set_state(SimState::ABORT);
    exit(-1);
}

static void hook_ebreak_exit(void *ctx) {
    auto cpu = static_cast<Simlator*>(ctx);
    // ebreak：a0(x10) 是退出码（沿用 S2 前 handle_sys_brk 的语义）
    print_trap_state(cpu, (int)cpu->get_gpr(10));
    cpu->set_state(SimState::END);
}

Simlator::Simlator(IDut* DUT) :
    sim_state(STOP), dut(DUT) {
    statistic = new CPU_Statistic();
    statistic->reset();
    config = new CPU_Config();
    dut_data = new DUT_data();
    npc_state = new NPC_State();
#if SIM_ITRACE
    itracer = new InstTracer();
#endif
#if SIM_WAVE
    // 波形的 trace/dump 由适配器实现（IDut::wave_on/wave_off），引擎只决定路径与时机
    config->vcd_path = std::getenv("VCD_FILE") ? std::getenv("VCD_FILE") : "waveform.vcd";
    dut->wave_on(config->vcd_path.c_str());
    wave_opened = true;
#endif
    DutHooks hooks;
    hooks.ctx = this;
    hooks.fatal_trap = hook_fatal_trap;
    hooks.ebreak_exit = hook_ebreak_exit;
    dut_hooks_install(hooks);
    instance = this;
}

Simlator::~Simlator() {
    close_wave();
    dut_hooks_install(DutHooks());   // 钩子里存着 this，先解绑再析构
    delete statistic;
    delete config;
    delete dut_data;
    delete npc_state;
#if SIM_ITRACE
    delete itracer;
#endif
    instance = nullptr;
}

// 时钟翻转与波形 dump 都在适配器里（IDut::tick）；VCD 时间戳由适配器自己逐半沿递增
void Simlator::clock_tick(uint64_t n) {
    dut->tick(n);
}

void Simlator::init(int argc, char **argv) {
    config->parse(argc, argv);
    // 不在这里 reset：等 init_monitor→load_image 装好镜像后再复位
    init_DUT_state();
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

extern void difftest_step(vaddr_t npc_pc, vaddr_t npc_next_pc);
extern void wp_scan_wp();

void Simlator::execute(uint64_t n) {
    sim_in_execute = 1;
    for (uint64_t i = 0; i < n && sim_state == RUNNING && !sim_signal; ++i) {
        // fire 在提交沿之前为高：本拍上升沿才会写回 GPR / 更新 PC。
        // 必须先采样再 clock，提交后再做 DiffTest。
        dut->sample(snap);
        bool inst_valid = !snap.in_reset && snap.fire;
        vaddr_t commit_pc = snap.pc;
        vaddr_t commit_next_pc = snap.next_pc;
        uint32_t commit_inst = snap.inst;
        // 这三个量只在 difftest / ITRACE 打开时被消费（S2 前也是这样）；关掉时显式"已读"，
        // 免得 -Wall 下出现 unused-variable
        (void)commit_pc; (void)commit_next_pc; (void)commit_inst;

        clock_tick(1);
        statistic->cycle_nr++;
        // 边沿后的核状态：看门狗打印与 npc_state 用（寄存器堆不在这里采，见 get_gpr/update_DUT_state）
        dut->sample(snap);

        if (inst_valid) {
            statistic->inst_nr++;
        }

        /* ---- 看门狗：防止程序跑飞后仿真无限推进 ----
         * 1) 连续 stall_max 拍没有指令退休：核内状态机卡死、总线无响应，或非法指令空转
         * 2) 总周期超过 cycle_max（可选，CYCLES=n）：还在退休指令但已经跑飞（如死循环）
         */
        idle_cycles = inst_valid ? 0 : idle_cycles + 1;
        char wd_reason[128];
        const char* wd_hit = nullptr;
        if (config->stall_max != 0 && idle_cycles >= config->stall_max) {
            snprintf(wd_reason, sizeof(wd_reason), "no instruction committed in the last %lu cycles", idle_cycles);
            wd_hit = wd_reason;
        } else if (config->cycle_max != 0 && statistic->cycle_nr >= (uint64_t)config->cycle_max) {
            snprintf(wd_reason, sizeof(wd_reason), "cycle budget CYCLES=%d exceeded", config->cycle_max);
            wd_hit = wd_reason;
        }
        if (wd_hit != nullptr) {
            print_watchdog_state(this, wd_hit);  // 打印诊断信息后退出，不再返回
        }

#if SIM_DIFFTEST
        if (inst_valid) {
            update_DUT_state();
            difftest_step(commit_pc, commit_next_pc);
        }
#endif

#if SIM_WATCHPOINT
        if (inst_valid) {
            wp_scan_wp();
        }
#endif

#if SIM_ITRACE
        if (inst_valid) {
            char asm_str[128];
            itracer->disassemble(asm_str, sizeof(asm_str), commit_pc, (uint8_t*)&commit_inst, 4);
            snprintf(npc_state->logbuf, sizeof(npc_state->logbuf),
            ANSI_FG_BLUE "[cycle=%lu] [inst_nr=%lu] [PC=0x%08x] inst: %08x %s\n" ANSI_NONE,
            statistic->cycle_nr, statistic->inst_nr, commit_pc, commit_inst, asm_str);
            printf("%s", npc_state->logbuf);
            itracer->push_irring(npc_state->logbuf);
        }
#endif
        npc_state->current_pc = snap.pc;
        npc_state->next_pc = snap.next_pc;
    }
    sim_in_execute = 0;
    if (sim_signal) {
        perf_report();
        printf("\nSimulation interrupted by signal %d at PC=0x%08x after [%lu] inst [%lu] cycles\n",
               (int)sim_signal, get_pc(), statistic->inst_nr, statistic->cycle_nr);
        exit(128 + sim_signal);
    }
}

void InstTracer::push_irring(const char* log) {
    strncpy(iring_buf[iring_head], log, sizeof(iring_buf[0]) - 1);
    iring_buf[iring_head][sizeof(iring_buf[0]) - 1] = '\0';
    iring_head = (iring_head + 1) % IRING_SIZE;
}

void InstTracer::print_irring() {
    int idx = iring_head;
    printf(ANSI_FMT("--------------Instruction Ring Buffer (last %d instructions)-------------:\n",
    ANSI_FG_CYAN), IRING_SIZE);
    for (int i = 0; i < IRING_SIZE; ++i) {
        idx = (idx - 1 + IRING_SIZE) % IRING_SIZE;
        if (iring_buf[idx][0] != '\0') {
            Trace("Iring", ANSI_FG_YELLOW, "%s", iring_buf[idx]);
        }
    }
    printf(ANSI_FMT("--------------End of Instruction Ring Buffer-------------\n", ANSI_FG_CYAN));
}


extern uint64_t get_time_internal();
bool Simlator::reset() {
    sim_state = RUNNING;
    // 复位时序（保持拍数 + 引脚默认值）由适配器实现：两个平台的顶层都是 clock + 高有效 reset
    dut->reset_sequence();
    statistic->reset();
    idle_cycles = 0;
    statistic->boot_time = get_time_internal();
    return true;
}

void Simlator::run() {
    if (sim_state == RUNNING) {
    #if ALWAYS_RUN
        while (true) {
            execute(1);
        }
    #else
        execute(-1);
    #endif
    }
}

word_t Simlator::get_gpr(int idx) const {
    if (idx < 0 || idx >= NR_GPR) {
        SIMERROR("Invalid GPR index: %d\n", idx);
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
    SIMERROR("Invalid register name: %s\n", name);
    return 0xdeadbeef;
}

void Simlator::init_DUT_state() {
    memset(dut_data, 0, sizeof(DUT_data));
    dut->sample(snap);
    dut_data->pc = snap.pc;
}

void Simlator::update_DUT_state() {
    dut->sample(snap);
    dut->sample_regs(snap);
    for (int i = 0; i < NR_GPR; i++) {
        dut_data->gpr[i] = snap.gpr[i];
    }
    dut_data->pc = snap.pc;
}

void Simlator::init_NPC_state() {
    npc_state->state = sim_state;
    dut->sample(snap);
    npc_state->current_pc = snap.pc;
    npc_state->next_pc = snap.next_pc;
}

word_t Simlator::mem_read(vaddr_t addr, int len) {
    return vaddr_read(addr, len);
}

void Simlator::mem_write(vaddr_t addr, int len, word_t data) {
    extern void vaddr_write(vaddr_t addr, int len, word_t data);
    vaddr_write(addr, len, data);
}

word_t isa_reg_str2val(const char* name, bool *success) {
    if (Simlator::instance) {
        *success = true;
        uint32_t val = Simlator::instance->get_gpr(name);
        if (val == 0xdeadbeef) {
            *success = false;
        }
        return val;
    } else {
        SIMERROR("Simulator instance is not initialized!");
        *success = false;
        return 0xdeadbeef;
    }
}

void isa_reg_display() {
    if (Simlator::instance) {
        auto cpu = Simlator::instance;
        printf("\n------------------------- Register Dump -------------------------\n");
        for (int i = 0; i < NR_GPR; i++) {
            printf("%-4s= 0x%08x  ", rv32_reg_name[i], cpu->get_gpr(i));
            if ((i + 1) % 8 == 0) {
                printf("\n");
            }
        }
        printf("-----------------------------------------------------------------\n");
    } else {
        SIMERROR("Simulator instance is not initialized!");
    }
}

extern "C" {
    const char* get_img_path() {
        if (Simlator::instance) {
            const char *img_path = Simlator::instance->get_img_path();
            printf("Current loaded image: %s\n", img_path);
            return img_path;
        } else {
            SIMERROR("Simulator instance is not initialized!");
            return nullptr;
        }
    }
}
