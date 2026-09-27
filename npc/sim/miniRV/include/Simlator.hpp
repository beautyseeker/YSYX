#ifndef __SIMULATOR_HPP__
#define __SIMULATOR_HPP__

#include "dut_top.h"
#include "isa.h"
#include <string>
#include "verilated.h"
// CONFIG_WAVE 仅由 Makefile TRACE=1 注入；勿在此硬编码 #define CONFIG_WAVE
#ifdef CONFIG_WAVE
#include "verilated_vcd_c.h"
#endif

// 仿真状态定义（保持与 SDB 同步）
enum SimState { RUNNING, STOP, ABORT, QUIT, END };

// 看门狗默认阈值：连续多少个周期没有指令退休，就认为程序跑飞或核/总线卡死
// 合法访存的等待最坏只有几百拍（XIP 读 FLASH 平均 287 拍），这里留了约 3 个数量级余量
#define WATCHDOG_STALL_CYCLES 200000

struct NPC_State {
    SimState state;
    vaddr_t halt_pc;
    uint32_t halt_ret;
    vaddr_t current_pc;
    vaddr_t next_pc;
    char logbuf[128];
};


struct CPU_Statistic
{
    uint64_t sim_tick;
    uint64_t cycle_nr;
    uint64_t inst_nr;
    uint64_t boot_time;
    uint64_t branch_cnt;
    uint64_t branch_miss;
    uint64_t jump_cnt;
    uint64_t load_cnt;
    uint64_t store_cnt;
    uint64_t ecall_cnt;
    uint64_t ebreak_cnt;
    uint64_t csr_cnt;
    uint64_t illegal_cnt;

    bool reset() {
        cycle_nr = 0;
        inst_nr = 0;
        boot_time = 0;
        branch_cnt = 0;
        branch_miss = 0;
        jump_cnt = 0;
        load_cnt = 0;
        store_cnt = 0;
        ecall_cnt = 0;
        ebreak_cnt = 0;
        csr_cnt = 0;
        illegal_cnt = 0;
        return true;
    }
};

struct CPU_Config {
    std::string img_path;
    std::string vcd_path;
    int cycle_max = 0;                          // CYCLES=n: 总周期上限，0 = 不限制
    uint64_t stall_max = WATCHDOG_STALL_CYCLES; // STALL=n: 连续无指令退休的周期上限，0 = 关闭
    uint64_t load_inst_num = 0;

    inline void parse(int argc, char **argv) {
        for (int i = 1; i < argc; ++i) {
            if (strncmp(argv[i], "/home", 5) == 0) {
                img_path = argv[i];
            } else if (strncmp(argv[i], "CYCLES=", 7) == 0) {
                cycle_max = atoi(argv[i] + 7);
            } else if (strncmp(argv[i], "DOG=", 6) == 0) {
                stall_max = strtoull(argv[i] + 6, nullptr, 10);
            } else if (strncmp(argv[i], "VCD=", 4) == 0) {
                vcd_path = argv[i] + 4;
            }
        }
    }

    inline const char* get_filename() const {
        const char* filename = strrchr(img_path.c_str(), '/');
        if (filename) {
            return filename + 1;
        } else {
            return img_path.c_str();
        }
    }

};

class InstTracer {
private:
    static const int IRING_SIZE = 16;
    char iring_buf[IRING_SIZE][256];
    int iring_head;
    const char* empty_str = "empty";
public:
    InstTracer(int size = IRING_SIZE) : iring_head(0) {
        for (int i = 0; i < IRING_SIZE; ++i) {
            strncpy(iring_buf[i], empty_str, sizeof(iring_buf[i]) - 1);
            iring_buf[i][sizeof(iring_buf[i]) - 1] = '\0';
        }
    }
    void disassemble(char *asm_str, int asm_size, uint64_t pc, uint8_t *code, int nbyte);
    void init_disasm();
    void push_irring(const char* log);
    void push_irring(vaddr_t pc);
    void print_irring();
};


class Simlator {
private:
    // 2. 内部仿真计数器
    CPU_Statistic* statistic;
    CPU_Config* config;
    SimState sim_state;
    bool finalized = false;
    uint64_t idle_cycles = 0;   // 距上一次指令退休已经过去的周期数，看门狗判定用

    void clock_tick(uint64_t n);

public:
    DutTop* top;
    DUT_data* dut_data;
    NPC_State* npc_state;
    IFDEF(CONFIG_WAVE, VerilatedVcdC* tfp = nullptr);
    IFDEF(CONFIG_ITRACE, InstTracer* itracer);
    static Simlator* instance;

    Simlator(DutTop* DUT);
    ~Simlator();

    // --- 仿真初始化接口 ---
    // 构造函数中完成仿真环境的初始化，包括加载镜像、设置初始状态等
    bool load_rom(const char* rom_path);
    bool load_ram(const char* ram_path);

    // --- 核心驱动接口 ---
    void execute(uint64_t n);      // 推动时钟翻转 n 次
    bool reset();
    void run();
    void init(int argc, char **argv);

    // 穿过 SoC 层次访问 ysyx_26020061（public_flat_rd）
    vaddr_t get_pc() const { return DUT_CPU_SIG(top->rootp, PC_current); }
    vaddr_t get_pc_next() const { return DUT_CPU_SIG(top->rootp, PC_next); }
    word_t get_inst() const { return DUT_CPU_SIG(top->rootp, instruction); }
    bool get_fire() const { return DUT_CPU_SIG(top->rootp, fire); }
    bool in_reset() const { return top->reset != 0; }
    word_t get_gpr(int idx) const;
    word_t get_gpr(const char *name) const;
    
    // --- 内存访问接口 ---
    // 供 SDB 扫描内存或 DiffTest 使用
    word_t mem_read(vaddr_t addr, int len);
    void mem_write(vaddr_t addr, int len, word_t data);

    // --- 仿真控制接口 ---
    SimState get_state() const { return sim_state; }
    void set_state(SimState s) { sim_state = s; }
    // 执行 RTL 的 final 块（性能计数器报告）；进程里只能执行一次
    // PERF=1 时报告同时写入环境变量 PERF_FILE 指定的文件
    void perf_report();
    // 冲刷并关闭 VCD；exit() 不会析构栈上的 Simlator，需要由 atexit 调用
    void close_wave();
    CPU_Statistic* get_statistic() const { return statistic; }
    const char* get_img_name() const { return config->get_filename(); }
    const char* get_img_path() const { return config->img_path.c_str(); }
    void init_DUT_state();
    void update_DUT_state();
    void init_NPC_state();
};

#endif
