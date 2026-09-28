#include "monitor.h"


void init_rand();
void init_log(const char *log_file);
void init_mem();
void init_difftest(const std::string &ref_so_file, long img_size, int port);
void init_sdb();
void init_elf(const char *filename);
void sdb_mainloop();


static void welcome() {
#if SIM_ITRACE
  Log("Instruction trace: %s", ANSI_FMT("ON", ANSI_FG_GREEN));
#else
  Log("Instruction trace: %s", ANSI_FMT("OFF", ANSI_FG_RED));
#endif
  Log("Build time: %s, %s", __TIME__, __DATE__);
  printf("Welcome to %s!\n", ANSI_FMT(str(ISA-PLATFORM), ANSI_FG_YELLOW ANSI_BG_RED));
  printf("For help, type \"help\"\n");
}

void print_statistic(Simlator* sim) {
    SIMLOG("---------------------Simulation end statistics-------------------------");
    auto &stat = sim->get_statistic();
    extern uint64_t get_uptime();
    if (stat.inst_nr > 0 && stat.cycle_nr > 0) {
        uint64_t sim_time_us = get_uptime();
        SIMLOG("%s Simulation time: %.3f ms MIPS: %.6f", 
        sim->get_img_name(), sim_time_us / 1000.0, 
        float(stat.inst_nr) / sim_time_us);
        SIMLOG("Cycles executed:%lu Instructions executed:%lu CPI: %.2f", 
            stat.cycle_nr, stat.inst_nr,
            (double)stat.cycle_nr / stat.inst_nr);
    }
    SIMLOG("-----------------------------------------------------------------------");
}

void print_trap_state(Simlator* sim, int state) {
  sim->perf_report();
  auto &stat = sim->get_statistic();
  double cpi = (stat.inst_nr > 0)
                 ? (double)stat.cycle_nr / (double)stat.inst_nr
                 : 0.0;
    if(state == 0) {
        printf(ANSI_FMT("program %s exec [%lu] inst cost [%lu] cycles CPI=%.2f HIT A GOOD TRAP!\n", ANSI_FG_GREEN),
        sim->get_img_name(), stat.inst_nr, stat.cycle_nr, cpi);
        sim->set_state(SimState::END);
    } else {
        printf(ANSI_FMT("program %s exec [%lu] inst cost [%lu] cycles CPI=%.2f HIT A BAD TRAP!\n", ANSI_FG_RED),
        sim->get_img_name(), stat.inst_nr, stat.cycle_nr, cpi);
        sim->set_state(SimState::ABORT);
        exit(-1);
    }
}

void print_watchdog_state(Simlator* sim, const char* reason) {
    sim->set_state(SimState::ABORT);
    /* RTL 的 final 块在 exit() 之后不会被执行，性能报告要在这里先跑掉 */
    sim->perf_report();
    auto &stat = sim->get_statistic();
    printf(ANSI_FMT("\n[Watchdog] %s stopped at PC=0x%08x: %s", ANSI_FG_RED) "\n",
           sim->get_img_name(), sim->get_pc(), reason);
    printf(ANSI_FMT("[Watchdog] %lu inst / %lu cycles executed, the program may run away or hang", ANSI_FG_RED) "\n",
           stat.inst_nr, stat.cycle_nr);
    printf(ANSI_FMT("[Watchdog] tune the threshold with STALL=<cycles> (0 = off) / CYCLES=<cycles>", ANSI_FG_RED) "\n");
    isa_reg_display();
    // S4：各功能追加自己的诊断信息（ITRACE 打指令环）。位置与 S4 前的
    // `#if SIM_ITRACE sim->itracer->print_irring(); #endif` 完全一致。
    sim->report_diagnostics();
    exit(-1);
}

void sdb_set_batch_mode();

// -----------------------------------------------------------------------------
// 镜像装载（S4）：路径来自 Config（唯一的命令行解析点）。S4 前本文件另有一份 parse_args，
// 与引擎的 CPU_Config::parse 分头记镜像路径，且两处口径不同（见 core/Config.hpp 头注释）。
// -----------------------------------------------------------------------------
static long load_img(const Config &cfg) {
  if (cfg.img_path().empty()) {
    Log("No image is given. Use the default build-in image.");
    return 4096; // built-in image size
  }

  long size = Simlator::get_instance().load_image(cfg.img_path());   // 转投 IDut::load_image
  Log("The image is %s, size = %ld", cfg.img_path().c_str(), size);
  return size;
}

void init_monitor(int argc, char *argv[]) {
  /* Perform some global initialization. */

  /* 命令行参数已由 Config 在 Simlator::init() 里解析完（S4：全工程唯一的解析点）。
     这里只消费结果，并保持 S4 前的打印内容与顺序（12 例对拍要求日志逐字节一致）。 */
  Simlator &sim = Simlator::get_instance();
  const Config &cfg = sim.get_config();

  if (cfg.batch()) sdb_set_batch_mode();
  for(int i = 0; i < argc; i++) {
    printf("Monitor parse Argument %d: %s\n", i, argv[i]);
  }
  printf("Parsed arguments:log_file=%s, diff_so_file=%s, difftest_port=%d, elf_file=%s, img_file=%s\n",
  Config::c_str_or_null(cfg.log_file()), Config::c_str_or_null(cfg.diff_so()), cfg.difftest_port(),
  Config::c_str_or_null(cfg.elf_file()),
  cfg.img_path().empty() ? "(null)" : cfg.img_path().c_str());  // 未给镜像时旧代码印的就是 (null)
  /* Set random seed. */
  // init_rand();

  /* Open the log file. */
  // init_log(log_file);

  /* Initialize memory. */
  init_mem();

  /* Perform ISA dependent initialization. */
  // init_isa();

  /* Load the image to memory. This will overwrite the built-in image. */
  long img_size = load_img(cfg);

  /* 镜像装好后再复位，保证复位后第一拍就能取到真实指令 */
  sim.reset();
  sim.init_DUT_state();

  /* Initialize differential testing. */
  init_difftest(cfg.diff_so().value_or(std::string()), img_size, cfg.difftest_port());

  /* Initialize the simple debugger. */
  init_sdb();

  /* 各功能自己的运行期初始化（S4：ITRACE 加载 capstone）。位置与 S4 前直呼
     Simlator::instance->itracer->init_disasm() 一致：init_sdb() 之后、welcome() 之前。 */
  sim.init_observers();

  // 函数 trace 未在仿真器里实现（保留了 --elf 解析，将来做 FTRACE 时接上）
  // #if SIM_FTRACE
  // init_elf(elf_file);
  // #endif

  /* Display welcome message. */
  welcome();

  sdb_mainloop();
}


