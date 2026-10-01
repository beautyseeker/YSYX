/***************************************************************************************
* Copyright (c) 2014-2024 Zihao Yu, Nanjing University
*
* NEMU is licensed under Mulan PSL v2.
* You can use this software according to the terms and conditions of the Mulan PSL v2.
* You may obtain a copy of Mulan PSL v2 at:
*          http://license.coscl.org.cn/MulanPSL2
*
* THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
* EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
* MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
*
* See the Mulan PSL v2 for more details.
***************************************************************************************/

#include <dlfcn.h>
#include <isa.h>
#include "Simlator.hpp"
#include "core/Observer.hpp"
#include "difftest.h"

#define __EXPORT __attribute__((visibility("default")))
enum { DIFFTEST_TO_DUT, DIFFTEST_TO_REF };
typedef struct DiffTestMode DiffTestMode;


void (*ref_difftest_memcpy)(paddr_t addr, void *buf, size_t n, bool direction) = NULL;
void (*ref_difftest_regcpy)(void *dut, bool direction) = NULL;
void (*ref_difftest_exec)(uint64_t n) = NULL;
void (*ref_difftest_raise_intr)(uint64_t NO) = NULL;

using memcpy_t = void (*)(paddr_t, void*, size_t, bool);
using regcpy_t = void (*)(void*, bool);
using exec_t   = void (*)(uint64_t);
using intr_t   = void (*)(uint64_t);
using init_t   = void (*)(int);
extern uint8_t* guest_to_host(paddr_t addr);

#if SIM_DIFFTEST
Simlator* sim = nullptr;

struct DiffTestMode {
  bool skip_ref; // whether to skip checking reference design for an instruction
  int skip_dut_nr_inst; // how many instructions to skip in DUT before checking with reference design
  bool detatch_mode; // whether to detatch from reference design, i.e. not doing differential testing
};


static bool is_skip_ref = false;
static int skip_dut_nr_inst = 0;
static bool is_detatch_mode = false;
static long IMG_SIZE = 0;

// this is used to let ref skip instructions which
// can not produce consistent behavior with NEMU
extern "C" void difftest_skip_ref() {
  if(is_detatch_mode) return;
  is_skip_ref = true;
  // If such an instruction is one of the instruction packing in QEMU
  // (see below), we end the process of catching up with QEMU's pc to
  // keep the consistent behavior in our best.
  // Note that this is still not perfect: if the packed instructions
  // already write some memory, and the incoming instruction in NEMU
  // will load that memory, we will encounter false negative. But such
  // situation is infrequent.
  skip_dut_nr_inst = 0;
}

void difftest_detach() {
  is_detatch_mode = true;
}

void difftest_attach() {
  is_detatch_mode = false;
  ref_difftest_regcpy(&sim->get_dut_data(), DIFFTEST_TO_DUT);
  ref_difftest_memcpy(RESET_VECTOR, guest_to_host(RESET_VECTOR), IMG_SIZE, DIFFTEST_TO_REF);
}

// this is used to deal with instruction packing in QEMU.
// Sometimes letting QEMU step once will execute multiple instructions.
// We should skip checking until NEMU's pc catches up with QEMU's pc.
// The semantic is
//   Let REF run `nr_ref` instructions first.
//   We expect that DUT will catch up with REF within `nr_dut` instructions.
// dut与ref的cpu状态可能因为环境差异(例如访问MMIO外设/陷入中断)而不一致，
// 但是ref侧感知不到这种dut的IO或中断环境变化，如果ref依旧执行就可能触发验证diff
// 因此ref侧在遭遇环境变化指令时，通过调用`skip_dut_nr_inst`来强制跳过dut的环境指令，
// 允许ref无条件相信dut的状态变化,同步两者的cpu状态，使验证流程继续运行

void difftest_skip_dut(int nr_ref, int nr_dut) {
  if(is_detatch_mode) return;
  skip_dut_nr_inst += nr_dut;

  while (nr_ref -- > 0) {
    ref_difftest_exec(1);
  }
}

void init_difftest(const std::string &ref_so_file, long img_size, int port) {
  sim = &Simlator::get_instance();
  Assert(!ref_so_file.empty(), "DiffTest needs a reference .so (use --diff=REF_SO)");

  void *handle = dlopen(ref_so_file.c_str(), RTLD_LAZY);
  assert(handle);

  // 2. 使用 reinterpret_cast 进行类型转换
  ref_difftest_memcpy = reinterpret_cast<memcpy_t>(dlsym(handle, "difftest_memcpy"));
  assert(ref_difftest_memcpy);

  ref_difftest_regcpy = reinterpret_cast<regcpy_t>(dlsym(handle, "difftest_regcpy"));
  assert(ref_difftest_regcpy);

  ref_difftest_exec = reinterpret_cast<exec_t>(dlsym(handle, "difftest_exec"));
  assert(ref_difftest_exec);

  ref_difftest_raise_intr = reinterpret_cast<intr_t>(dlsym(handle, "difftest_raise_intr"));
  assert(ref_difftest_raise_intr);

  init_t ref_difftest_init = reinterpret_cast<init_t>(dlsym(handle, "difftest_init"));
  assert(ref_difftest_init);

  Log("Differential testing: %s", ANSI_FMT("ON", ANSI_FG_GREEN));
  Log("The result of every instruction will be compared with %s. ", ref_so_file.c_str());

  ref_difftest_init(port);
  IMG_SIZE = img_size;
  ref_difftest_memcpy(RESET_VECTOR, guest_to_host(RESET_VECTOR), img_size, DIFFTEST_TO_REF);
  ref_difftest_regcpy(&sim->get_dut_data(), DIFFTEST_TO_REF);
}

bool isa_difftest_checkregs(DUT_data *ref_r, vaddr_t pc) {
  for (int i = 0; i < NR_GPR; i++) {
    if (ref_r->gpr[i] != sim->get_gpr(i)) {
      Log(ANSI_FG_RED "Register %s mismatch at pc = " FMT_WORD ": ref = " FMT_WORD ", dut = " FMT_WORD "\n" ANSI_NONE,
          rv32_reg_name[i], pc, ref_r->gpr[i], sim->get_gpr(i));
      trace_event(sim, (uint32_t)pc, (uint32_t)sim->get_inst(),
                  "difftest MISMATCH %s: ref=0x%08x dut=0x%08x",
                  rv32_reg_name[i], (uint32_t)ref_r->gpr[i], (uint32_t)sim->get_gpr(i));
      return false;
    }
  }
  if (ref_r->pc != sim->get_pc()) {
    Log(ANSI_FG_RED "PC mismatch: ref = " FMT_WORD ", dut = " FMT_WORD "\n" ANSI_NONE, ref_r->pc, sim->get_pc());
    trace_event(sim, (uint32_t)pc, (uint32_t)sim->get_inst(),
                "difftest MISMATCH pc: ref=0x%08x dut=0x%08x",
                (uint32_t)ref_r->pc, (uint32_t)sim->get_pc());
    return false;
  }
  return true;
}

static void checkregs(DUT_data *ref, vaddr_t pc) {
  if (!isa_difftest_checkregs(ref, pc)) {
    sim->set_state(ABORT);
    isa_reg_display();
  }
}

void difftest_step(vaddr_t pc, vaddr_t next_pc) {
  if(is_detatch_mode) return;
  DUT_data ref_r;

  if (skip_dut_nr_inst > 0) {
    // 
    ref_difftest_regcpy(&ref_r, DIFFTEST_TO_DUT);
    if (ref_r.pc == next_pc) {
      skip_dut_nr_inst = 0;
      checkregs(&ref_r, next_pc);
      return;
    }
    skip_dut_nr_inst --;
    if (skip_dut_nr_inst == 0)
      panic("can not catch up with ref.pc = " FMT_WORD " at pc = " FMT_WORD, ref_r.pc, pc);
    return;
  }

  if (is_skip_ref) {
    // to skip the checking of an instruction, just copy the reg state to reference design
    // 主动跳过，让ref无条件信任DUT的寄存器状态
    ref_difftest_regcpy(&sim->get_dut_data(), DIFFTEST_TO_REF);
    is_skip_ref = false;
    return;
  }

  ref_difftest_exec(1);
  ref_difftest_regcpy(&ref_r, DIFFTEST_TO_DUT);

  checkregs(&ref_r, pc);
}

// -----------------------------------------------------------------------------
// DiffTestObserver（S3）：把 execute() 里 `#if SIM_DIFFTEST` 的提交后处理搬进观察者。
// 与 S3 前逐步一致：先 update_DUT_state()（沿后刷新 dut_data，regcpy/attach 用），再
// difftest_step(提交 pc, 沿后 pc)。只在退休拍比较，序号/时序与 S3 前完全相同。
// -----------------------------------------------------------------------------
namespace {

class DiffTestObserver : public CommitObserver {
public:
  explicit DiffTestObserver(Simlator &sim) : sim(sim) {}
  void on_commit(const CoreSnapshot &before) override {
    sim.update_DUT_state();
    difftest_step(before.pc, before.next_pc);
  }
private:
  Simlator &sim;   // 同名成员会遮蔽上面的全局 sim（那个是给 difftest_* 函数用的）
};

}  // namespace

std::unique_ptr<CommitObserver> make_difftest_observer(Simlator &sim) {
  return std::unique_ptr<CommitObserver>(new DiffTestObserver(sim));
}

#else

extern "C" void difftest_skip_ref() {}

void init_difftest(const std::string &ref_so_file, long img_size, int port) {
  // 空实现（SIM_DIFFTEST=0）：只为让 monitor.cpp 的调用点无需 #if（参数保持同一签名）
  (void)ref_so_file;
  (void)img_size;
  (void)port;
}

std::unique_ptr<CommitObserver> make_difftest_observer(Simlator &) {
  return nullptr;  // make DIFFTEST=1 才有差分测试
}
#endif
