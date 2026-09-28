#ifndef __SIMULATOR_HPP__
#define __SIMULATOR_HPP__

#include "simconfig.h"
#include "core/Config.hpp"     // 运行期配置（S4）：命令行解析的唯一入口
#include "core/IDut.hpp"       // DUT 边界契约：引擎**只**经它访问被测设计
#include "core/Observer.hpp"   // 每拍观察者（S3）：difftest / 监视点 / ITRACE / 看门狗
#include "isa.h"
#include <memory>
#include <string>
#include <vector>

// core 的寄存器个数常量与 ISA 层必须一致（IDut.hpp 的 kNrGpr 定义在 core 侧，S4 在此钉死）
static_assert(NR_GPR == kNrGpr, "kNrGpr (core/IDut.hpp) must equal ISA's NR_GPR");

// 仿真状态定义（保持与 SDB 同步）
enum SimState { RUNNING, STOP, ABORT, QUIT, END };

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

// 运行期配置（CPU_Config）与指令反汇编器（InstTracer）在 S4 各自搬了家：
//   * Config（原 CPU_Config）→ core/Config.hpp + src/core/config.cpp（唯一的命令行解析点）
//   * InstTracer → monitor/itrace.hpp（ITRACE 的私有状态，归观察者所有）

class Simlator {
private:
    // --- 内部状态（S4：值成员，构造即就绪，不再手工 new/delete）---
    // statistic 在构造里 reset()；config 在 init() 里 parse()；dut_data / npc_state 零初始化
    // （S4 前 npc_state 是 new 出来的未初始化内存，watchpoint 读 logbuf 时可能读到垃圾）。
    CPU_Statistic statistic{};
    Config config;
    DUT_data dut_data{};
    NPC_State npc_state{};
    SimState sim_state;
    bool finalized = false;
    // 每拍观察者（S3）：difftest / 监视点 / ITRACE / 看门狗。顺序即调用顺序，装配见
    // src/core/observers.cpp；引擎不感知任何功能开关。unique_ptr 由引擎持有，随对象释放。
    std::vector<std::unique_ptr<CommitObserver>> observers;

    // DUT 的所有权（S4）：适配器 dut_create() 交出 unique_ptr（S4 前是裸指针，谁都不释放）。
    std::unique_ptr<IDut> dut;
    // 单例（S4 收敛）：只经 get_instance() / try_instance() 访问，不再对外暴露裸指针变量。
    static Simlator *s_instance;

    // 本拍**沿前**的快照：提交信息（pc / next_pc / inst / fire / in_reset），由 step() 每拍
    // 刷新后交给观察者；放成员而非局部量，观察者即可按 const 引用直接读，不必每拍拷贝。
    CoreSnapshot snap_commit;
    // 最近一次采样的核状态（沿**后**）：get_pc() 等访问器读它；gpr 由 get_gpr() 按需刷新。
    // mutable：const 访问器也要刷新寄存器堆（IDut::sample_regs）
    mutable CoreSnapshot snap;
#if SIM_WAVE
    bool wave_opened = false;   // close_wave() 要幂等（atexit 与析构都会调），由引擎记账
#endif

    void clock_tick(uint64_t n);
    void step();                // 单拍主循环：采样 → 推进时钟 → 通知观察者（S3，见 core/Observer.hpp）
    void attach_observers();    // 装配观察者（src/core/observers.cpp），由 init() 调用

public:
    // --- 单例入口（S4 收敛）---
    // get_instance()：只用在"必须有引擎"的地方（不成立就是程序错误，直接断言）；
    // try_instance()：引擎可能尚未构造或已经析构的地方（atexit、RTL 回调），返回 nullptr
    // 时调用方自己决定怎么处理（S4 前是所有调用点各自判空 `Simlator::instance`）。
    static Simlator &get_instance();
    static Simlator *try_instance() { return s_instance; }

    explicit Simlator(std::unique_ptr<IDut> DUT);
    ~Simlator();
    // 引擎持有 DUT 所有权与观察者表，S4 起禁止拷贝（S4 前隐式可拷贝：一旦拷出去就会有两个
    // 对象共享同一份 dut_data/观察者，析构时双重释放）
    Simlator(const Simlator &) = delete;
    Simlator &operator=(const Simlator &) = delete;

    // --- 仿真初始化接口 ---
    // 构造只建立内部状态（值成员 + DUT 所有权）；镜像装载、观察者装配在 init()/init_monitor()
    bool load_rom(const char* rom_path);
    bool load_ram(const char* ram_path);

    // --- 核心驱动接口 ---
    void execute(uint64_t n);      // 推动时钟翻转 n 次
    bool reset();
    void run();
    void init(int argc, char **argv);

    // --- DUT 信号（读最近一次每拍采样的快照，不再有层次化路径）---
    // 采样时刻：execute() 在时钟上升沿前采一次（提交信息），沿后再采一次（新的 PC / 看门狗
    // 打印 / npc_state）；寄存器堆另由 get_gpr() 按需刷新。
    vaddr_t get_pc() const { return snap.pc; }
    vaddr_t get_pc_next() const { return snap.next_pc; }
    word_t get_inst() const { return snap.inst; }
    bool get_fire() const { return snap.fire; }
    bool in_reset() const { return snap.in_reset; }
    word_t get_gpr(int idx) const;      // 边沿后读寄存器堆（内部调 IDut::sample_regs）
    word_t get_gpr(const char *name) const;

    // --- 镜像装载（转投 IDut::load_image：npc 装 pmem，SoC 装 flash）---
    long load_image(const std::string &path) { return dut->load_image(path); }
    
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
    // --- 运行期状态访问（S4：引用，不再是裸指针成员）---
    CPU_Statistic &get_statistic() { return statistic; }
    DUT_data &get_dut_data() { return dut_data; }    // DiffTest 的 regcpy 接口需要地址
    NPC_State &get_npc_state() { return npc_state; } // 监视点 / ITRACE 读写 logbuf
    // 运行期配置（CYCLES/STALL 阈值等）：观察者只读（看门狗读 stall_max() / cycle_max()）
    const Config &get_config() const { return config; }
    const char *get_img_name() const { return config.img_name().c_str(); }
    const char *get_img_path() const { return config.img_path().c_str(); }

    // --- 观察者钩子的转发（S4）---
    // init_observers()：各功能自己的运行期初始化（ITRACE 加载 capstone）。调用点在 monitor.cpp，
    // 与 S4 前直呼 itracer->init_disasm() 的位置一致（init_sdb 之后、welcome 之前）。
    void init_observers();
    // report_diagnostics()：打印异常/看门狗报告时调用，各功能追加诊断信息（ITRACE 的指令环）
    void report_diagnostics();

    void init_DUT_state();
    void update_DUT_state();
    void init_NPC_state();
};

#endif
