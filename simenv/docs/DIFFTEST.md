# DiffTest 说明（simenv）

仿真器把 Verilator 编出的 RTL 当成被测设计（DUT），把一份参考 CPU（NEMU 编出来的 `.so`）当成标准答案：
**DUT 每退休一条指令，就让参考模型也执行一条，然后比较两边的通用寄存器和 PC**。对不上就中止仿真并打印寄存器现场。

记住三件事：编译期要有 `SIM_DIFFTEST=1`，运行期要有 `--diff=<REF_SO>`，参考库必须是**真正的 RV32E 共享库**（不是 PIE，也不是可执行文件）。

- 行为实现：`simenv/src/cpu/dut.cpp`（迁自 `nemu/src/cpu/difftest/dut.c`）
- 参考侧五个导出函数：`nemu/src/cpu/difftest/ref.c`
- 最后核对：**2026-09-29**（下文带“实测”的结论都是本轮真机验证过的命令与输出）

## 0. 现状速览（2026-09-29 实测）

| 环节 | 状态 | 证据 / 详见 |
|---|---|---|
| 机制链路（dlopen → init → memcpy → exec → regcpy → 逐条比较） | ✅ 通 | 修好起始对齐后，提交逐条全部一致、无 mismatch（gdb 计数 `difftest_step`：本轮 17 条、上一轮 31 条，条数不同见 §7.2） |
| 参考库构建 | ⚠️ 有陷阱 | `make -C nemu SHARE=1` 当前产出的是 **PIE 可执行文件**，`dlopen` 直接拒绝；覆盖 `LIBS` 又会丢 `-lSDL2`；§2 |
| npc 起始对齐（`init_DUT_state()` 不同步 GPR） | ✅ 已修 | 修前首比即报 `Register sp mismatch at pc = 0x8000000c: ref = 0x00000000, dut = 0x80009000`；修法已落地，见 §4.3 |
| 参考库的 NEMU 配置 | ❌ 与 npc 平台不匹配 | 参考模型带着**未初始化**的设备子系统在跑（`difftest_init()` 不调 `init_device()`）→ 随机 `SIGSEGV in vga_update_screen()`；串口地址 `0xa00003f8 ≠ 0x10000000` → `map.c:37` 断言；§7.2 |
| SoC 平台对拍 | ❌ 按现有接线不可用 | 镜像进 FLASH，参考模型读的是主机侧空 `pmem`；§7.3 |

一句话：**比对机制本身已经通了（npc 上逐条一致）；现在卡在参考模型的初始化/设备配置，以及 SoC 的镜像来源。**

## 1. 两层开关

DiffTest 要同时满足编译期和运行期，缺一则不会比对。

| 层 | 怎么给 | 不起作用时的表现 |
|---|---|---|
| 编译期 | `make ... DIFFTEST=1` | `SIM_DIFFTEST` 为 0（`simenv/include/simconfig.h`）：`init_difftest()` 是空函数、观察者工厂返回空指针、主循环里没有比对 |
| 运行期 | `DIFF_SO=/path/to/xxx-so`（Makefile 铺成 `--diff=`）或直接给二进制 `--diff=` | `DIFFTEST=1` 但没传 `.so`：`init_difftest()` 里 `Assert(!ref_so_file.empty(), "DiffTest needs a reference .so (use --diff=REF_SO)")` |

Makefile 侧（`simenv/Makefile`）的接线：

```make
DIFFTEST ?= 0
override DIFFTEST := $(if $(filter 1,$(DIFFTEST)),1,0)          # 只认 1
FEATURE_CFLAGS := ... -DSIM_DIFFTEST=$(DIFFTEST) ...             # 显式 0/1 注入 C++
V_DIFF := $(if $(filter 1,$(DIFFTEST)),-diff,)                   # 进 BUILD_VARIANT
BUILD_DIR ?= $(SIM_HOME)/build/$(PLATFORM)$(BUILD_VARIANT)       # npc 默认 → build/npc-diff/
SIM_ARGS += $(if $(DIFF_SO),$(if $(wildcard $(DIFF_SO)),--diff=$(DIFF_SO),),)   # 文件不存在就静默不传！
```

两个后果要记住：

- `DIFFTEST=1` 的二进制落在 **`simenv/build/npc-diff/`**（还可能叠 `-itrace`/`-nort` 等后缀），和默认的 `build/npc/` 不是同一份，改开关必须重编。
- `DIFF_SO` 路径写错（尤其 `.so` 名字写错）时 Makefile **不报错**，只是不传 `--diff=`，于是“差分测试开了但什么都没比”。启动日志里的
  `Parsed arguments:...diff_so_file=(null)...` 就是这种情况（实测输出格式）。

命令行本身（`src/core/config.cpp`）只有两个相关选项：

```text
-b,--batch          run with batch mode
-d,--diff=REF_SO    run DiffTest with reference REF_SO
-p,--port=PORT      run DiffTest with port PORT
```

`-p/--port` 会传给 `difftest_init(port)`；当前 NEMU 的 `difftest_init` 不使用这个端口，只做 `init_mem()` 与 `init_isa()`。

## 2. 造一份能用的参考库

参考库就是 NEMU 本身，只是要用 `SHARE=1` 编成共享库（`nemu/scripts/build.mk`）：

```make
ifeq ($(SHARE),1)
SO = -so
CFLAGS += -fPIC -fvisibility=hidden      # 只有 __EXPORT 的符号对外可见
LDFLAGS += -shared -fPIC
endif
```

产物名是 `build/$(GUEST_ISA)-nemu-$(ENGINE)-so`（**后缀是字面量 `-so`，没有点**）。

### 2.1 先记住两个“名字”上的坑（实测）

1. **`GUEST_ISA` 来自 `CONFIG_ISA`，命令行传 `ISA=riscv32e` 不改变它**（`nemu/Makefile: GUEST_ISA ?= $(call remove_quote,$(CONFIG_ISA))`）。
   当前 `.config` 里 `CONFIG_ISA="riscv32"`，所以产物是 **`nemu/build/riscv32-nemu-interpreter-so`**；
   写成 `riscv32e-nemu-interpreter-so` 会得到一个不存在的路径 → `DIFF_SO` 被 Makefile 静默丢掉（见 §1）。
2. **“是不是 RV32E”由 `CONFIG_RVE=y` 决定**（16 个 GPR），与名字里的 `riscv32` 无关（`nemu/include/config/auto.conf: CONFIG_RVE=y`）。

### 2.2 当前 `.config` 下 `SHARE=1` 会产出 PIE（实测）

```console
$ make -C nemu SHARE=1 -j
$ file nemu/build/riscv32-nemu-interpreter-so
nemu/build/riscv32-nemu-interpreter-so: ELF 64-bit LSB pie executable, x86-64, ... not stripped
$ nm -D --defined-only nemu/build/riscv32-nemu-interpreter-so | grep -i difftest      # 空
$ python3 -c "import ctypes; ctypes.CDLL('nemu/build/riscv32-nemu-interpreter-so')"
OSError: ...: cannot dynamically load position-independent executable
```

根因是一行 `LIBS`：`nemu/src/filelist.mk:22`

```make
LIBS += $(if $(CONFIG_TARGET_NATIVE_ELF),-lreadline -ldl -pie,)
```

`CONFIG_TARGET_NATIVE_ELF=y` 时它把 `-pie` 追加到 `LIBS`，而链接命令是 `$(LD) -o $@ $(OBJS) $(LDFLAGS) $(ARCHIVES) $(LIBS)` —— `-pie` 排在 `-shared -fPIC` **之后**，把它覆盖掉：

```text
g++ -o .../riscv32-nemu-interpreter-so <objs> -O2 -O2 -shared -fPIC -lreadline -ldl -pie -lSDL2
```

于是：`dlopen` 失败 → `simenv` 的 `assert(handle)` 直接中止。

### 2.3 两条可用命令（`TARGET_SHARE` 是正路）

```bash
# 正路：让 NEMU 的 Kconfig 自己选“共享对象”目标（Kconfig: config TARGET_SHARE "Shared object (used as REF for differential testing)"）
make -C nemu menuconfig     # Build target → Shared object
make -C nemu                # 此时 CONFIG_TARGET_NATIVE_ELF=n，-pie 不会出现

# 不动 .config 的临时办法：命令行覆盖 LIBS（命令行变量优先于 filelist.mk 里的 +=）
#   ★ 覆盖 LIBS 会连 device 那边的 sdl2-config 一起丢掉，必须自己补回 SDL2：
make -C nemu SHARE=1 LIBS="-lreadline -ldl $(sdl2-config --libs)"
```

`LIBS` 里都有什么（两处 `+=`）：

```make
LIBS += $(if $(CONFIG_TARGET_NATIVE_ELF),-lreadline -ldl -pie,)   # nemu/src/filelist.mk:22
LIBS += $(shell sdl2-config --libs)                               # nemu/src/device/filelist.mk:30
```

漏掉 `-lSDL2` 的后果（实测 `LIBS="-lreadline -ldl"` 编出来的库）：

```console
$ readelf -d <so> | grep NEEDED          # 只有 libreadline.so.8 / libc.so.6，没有 libSDL2-2.0.so.0
$ python3 -c "import ctypes; ctypes.CDLL('<so>')"
OSError: <so>: undefined symbol: SDL_Init
```

这种库在 simenv 里**照样能跑**：`dut.cpp` 用的是 `dlopen(..., RTLD_LAZY)`，而参考模型从不调用 `SDL_*`，未定义符号一直没被解析；
但任何 `RTLD_NOW` 的加载器（例如 python ctypes）会当场报错。补回 `-lSDL2` 后：

```console
$ readelf -d <so> | grep NEEDED
 (NEEDED) 共享库：[libreadline.so.8]
 (NEEDED) 共享库：[libSDL2-2.0.so.0]
 (NEEDED) 共享库：[libc.so.6]
$ python3 -c "import ctypes; ..."        # 打印 5 个符号地址，无异常
('difftest_init', '0x718285e03d50')  ('difftest_memcpy', '0x718285e03c40')  ...
```

验证“这份库能不能用”（两条都要过）：

```console
$ file nemu/build/riscv32-nemu-interpreter-so | cut -c1-60
nemu/build/riscv32-nemu-interpreter-so: ELF 64-bit LSB shared object, x86-64, ...
$ nm -D --defined-only nemu/build/riscv32-nemu-interpreter-so | grep -i difftest
0000000000003d10 T difftest_exec
0000000000003d50 T difftest_init
0000000000003c40 T difftest_memcpy
0000000000003d20 T difftest_raise_intr
0000000000003c90 T difftest_regcpy
```

> 只有 `shared object` + 恰好这 5 个符号（`-fvisibility=hidden` 后仅 `__EXPORT` 可见）才算合格。

## 3. 参考模型的 ABI

仿真器 `dlopen` 参考库，取出五个符号。方向枚举两边各自定义，**数值必须一致**：`DIFFTEST_TO_DUT = 0`、`DIFFTEST_TO_REF = 1`。

| 符号 | 参考侧做的事 |
|---|---|
| `difftest_init(port)` | 初始化参考模型的内存与 ISA（当前实现不用 `port`） |
| `difftest_memcpy(addr, buf, n, dir)` | `TO_REF`：把 `buf` 灌进参考内存；`TO_DUT`：从参考内存取回 |
| `difftest_regcpy(buf, dir)` | `TO_REF`：用 `buf` 覆盖参考 CPU；`TO_DUT`：把参考 CPU 整块拷进 `buf` |
| `difftest_exec(n)` | 参考模型执行 `n` 条指令（走 NEMU 的 `cpu_exec`） |
| `difftest_raise_intr(NO)` | NEMU 里是 `assert(0)`；仿真器只 `dlsym`，从不调用 |

`regcpy` 按 `sizeof(CPU_state)` 整块拷贝，所以两边的结构布局必须逐字节一致。仿真器侧的载荷是 `simenv/include/isa.h` 的 `DUT_data`：

```c
typedef struct __attribute__((packed)) {
  word_t  gpr[NR_GPR];   // SIM_RVE=1 → 16
  vaddr_t pc;
  struct { word_t mstatus, mtvec, mepc, mcause, satp; } csr;
} DUT_data;              // 实测 sizeof(DUT_data) = 88 = 16*4 + 4 + 5*4
```

对应 NEMU 的 `riscv32_CPU_state`（`nemu/src/isa/riscv32/include/isa-def.h`）。注意：

- `DUT_data` 带 `packed`；仿真器固定 RV32E（`NR_GPR = 16`），参考库也必须是 `CONFIG_RVE=y`。
  编成 RV32I（32 个寄存器）两边大小不同，`memcpy` 会踩坏相邻字段。
- 真正参与判断的只有 `gpr[0..15]` 和 `pc`（`isa_difftest_checkregs`）。CSR 会随 `regcpy` 一起被搬走，但**不比较**。

## 4. 启动时怎么对齐（含一处已修缺陷）

`init_monitor()` 的顺序（`src/monitor/monitor.cpp`）：

```text
init_mem()           分配/清零主机侧 pmem
load_img(cfg)        把镜像装进 pmem@0x80000000（npc 平台）
sim.reset()          复位 RTL
sim.init_DUT_state() 记录 DUT 的 PC
init_difftest()      dlopen 参考库 → 灌内存 → 灌寄存器
```

`init_difftest()`（`src/cpu/dut.cpp:93-125`）做三件事：

1. `dlopen` + `dlsym` 五个符号（每个都 `assert`，缺一个就当场停）。
2. `ref_difftest_memcpy(RESET_VECTOR, guest_to_host(RESET_VECTOR), img_size, TO_REF)`
   —— 把主机 `pmem` 里从 `0x80000000` 开始的 **`img_size`** 字节（`load_image()` 的返回值，不是整个 `MSIZE`）灌进参考内存。
   `RESET_VECTOR = SIM_MBASE + SIM_PC_RESET_OFFSET`，两个平台都是 `0x80000000`。
3. `ref_difftest_regcpy(&sim->get_dut_data(), TO_REF)` —— 把 `dut_data` 灌进参考 CPU。

### 4.1 缺陷（已修）：`init_DUT_state()` 只采 PC，不采 GPR

修复**前**的 `src/Simulator.cpp`（现状见 §4.3）：

```cpp
void Simlator::init_DUT_state() {          // monitor.cpp:122 在 reset() 之后调用
    dut_data = DUT_data{};                 // 全清零
    dut->sample(snap);
    dut_data.pc = snap.pc;                 // 只写 PC；gpr[] 保持 0
}
```

于是参考模型拿到的是「**PC = 复位后 DUT 的 PC**，寄存器 = **全 0**」。

### 4.2 为什么这必然导致首比失配：复位窗口里有“看不见的执行”

复位时序是 `IDut::reset_sequence()`（`include/core/IDut.hpp:15,53` + `src/platform/npc.cpp`）：

```text
top->reset = 1; tick(15);      // kResetHoldCycles = 15
top->reset = 0; tick(15);      // 释放后还空转 15 拍
```

这 30 拍的 `tick()` **不经过 `Simlator::step()`**，所以采样与观察者都不跑；而 RTL 在 `reset` 拉低后立刻开始执行：

- `npc/vsrc/core/ysyx_26020061.sv:127`：`assign fire = ifu_valid && idu_ready;`
- `npc/vsrc/core/IFU.sv:74,76-81`：`ifu_valid = (current == HOLD)`，`if (fire) PC_current <= PC_next;`

实测该核 4 拍一条指令，于是“释放后 15 拍”里已经退休了 3 条。把镜像反汇编出来，前 4 条正好是：

```text
80000000 <_start>:
80000000: li   s0,0            # 不影响 sp
80000004: auipc sp,0x9         # sp = 0x80009004
80000008: addi sp,sp,-4        # sp = 0x80009000
8000000c: jal  80000044        # 第 4 条，引擎看到的第一条“退休”
```

所以引擎看到的第一条提交是 `pc = 0x8000000c`，而参考模型此刻才执行完第 1 条（`li s0,0`）——**两边差 3 条**：

```text
[dut.cpp:130 isa_difftest_checkregs] Register sp mismatch at pc = 0x8000000c: ref = 0x00000000, dut = 0x80009000
```

（gdb 断在 `difftest_step` 上确认过：**整场只被调用一次，`pc=0x8000000c`**；出错的 `sp` 正是被那 3 条“看不见的指令”改掉的。）

### 4.3 修法（已落地）：把复位后的 GPR 一起同步给参考模型

`init_DUT_state()` 里补上寄存器采样即可。**这处修改已经写进 `simenv/src/Simulator.cpp`**，不是临时补丁：

```cpp
void Simlator::init_DUT_state() {
    dut_data = DUT_data{};      // CSR 不参与比较，但仍给参考模型一份确定的值
    // 复位窗口里 RTL 已经开始执行了（reset 释放后到引擎接手之间还有若干拍不经过 step()），
    // 所以「初始状态」并不等于「复位向量 + 全零寄存器」，必须连 GPR 一起采。
    dut->sample(snap);
    dut->sample_regs(snap);
    for (int i = 0; i < NR_GPR; i++) {
        dut_data.gpr[i] = snap.gpr[i];
    }
    dut_data.pc = snap.pc;
}
```

修完之后同一条命令：**首比失配消失**，仿真能一路跑进程序，直到参考模型自己的设备子系统出事（§7.2）：

```text
[/simenv/src/cpu/dut.cpp:116 init_difftest] Differential testing: ON
[src/memory/paddr.c:52 init_mem] physical memory area [0x80000000, 0x87ffffff]     ← 参考模型开始执行
...
Haddress (0x10000000) is out of bound at pc = 0x8000003c                          ← 撞 UART（§7.2）
sim_TopNPC: src/isa/riscv32/local-include/reg.h:22: check_reg_idx: Assertion `idx >= 0 && idx < 16' failed.
```

gdb 断点计数（`/tmp/dt/count.cmd`，断 `difftest_step` 打印每次提交的 `pc/next_pc`）：

```text
commit pc=8000000c next=80000044      ← 第一条被比对的指令
commit pc=80000044 next=80000048
...
commit pc=8000048c next=80000490      ← 本轮 17 条；无任何 Register mismatch
```

对照修前（同一个镜像、同一条命令）：`difftest_step` 只被调用 1 次，就打印

```text
[dut.cpp:130 isa_difftest_checkregs] Register sp mismatch at pc = 0x8000000c: ref = 0x00000000, dut = 0x80009000
```

→ 比对链路本身是对的，之前失败纯粹是起始对齐问题。

> 提交条数会变（本轮 17、上一轮 31）不是比对本身的问题：参考模型带着未初始化的设备子系统在跑，崩点取决于**墙钟时间**（详见 §7.2）。
>
> 另一种等价思路：让“释放后 15 拍”不产生可见执行（例如把核停在第 1 条指令之前再开始 `step()`）。两种改法都只解决**起始对齐**。

## 5. 每条指令怎么比

主循环是 `Simlator::step()`，和 DiffTest 相关的时序：

```text
沿前 sample()            读 fire / pc / inst / in_reset（本拍上升沿还没写回寄存器）
clock_tick(1)            上升沿：提交 GPR、更新 PC
沿后 sample()            读新的 pc / next_pc（这一步不读 GPR）
若本拍退休 (fire && !in_reset):
    on_commit()
      update_DUT_state()   此刻才 sample_regs()，填 dut_data.gpr[] 与 dut_data.pc
      difftest_step(沿前 pc, 沿后 next_pc)
```

- 退休条件是**沿前的** `fire && !in_reset`（`fire` 在提交沿之前为高）。停顿拍、复位拍不会调用 `difftest_step`，参考模型也不往前走。
- GPR 必须在**时钟沿之后**采：沿前采样读到的是上一条的结果，拿去和“参考模型刚执行完这一条”比，会稳定错一拍。
- `difftest_step()` 的常态路径（`src/cpu/dut.cpp`）：
  1. `ref_difftest_exec(1)` —— 参考模型执行一条；
  2. `ref_difftest_regcpy(&ref_r, DIFFTEST_TO_DUT)` —— 把参考寄存器拷进本地 `ref_r`；
  3. 逐个比较 `ref_r.gpr[i]` 与 `sim->get_gpr(i)`，再比较 `ref_r.pc` 与 `sim->get_pc()`（`get_gpr` 会再采一次寄存器堆）；
  4. 任一不等：`sim_state = ABORT` + `isa_reg_display()`，主循环随即停止。
- 日志里的 `pc` 是**提交前**的 PC（这条指令的地址），用来定位是哪条指令算错。


## 6. 跳过与脱离

`dut.cpp` 里还有三组从 NEMU 原样留下的入口。`difftest_skip_ref()` 已接到设备访问上：串口写在 `serial.cpp` 的 `mmio_write()`，`mtime` 读在 `Timer.sv` 接受 AR 时通过 DPI 调用。`difftest_skip_dut` / `detach` / `attach` 仍然没有调用者。

| 函数 | 下一次 `difftest_step` 的行为 |
|---|---|
| `difftest_skip_ref()` | 不让参考模型执行；把 DUT 的 `dut_data` 写回参考 CPU（`TO_REF`），然后清掉跳过标志。用来放过“DUT 做了、参考模型不该跟着做”的一次提交，例如设备访问 |
| `difftest_skip_dut(nr_ref, nr_dut)` | 先让参考模型执行 `nr_ref` 条；之后 DUT 最多再退休 `nr_dut` 条且不比较，若参考 PC 已经等于 DUT 的 `next_pc` 则立刻比较并结束追赶；`nr_dut` 用尽仍没追上 → `panic` |
| `difftest_detach()` / `difftest_attach()` | 脱离期间 `difftest_step` 直接返回；`attach` 时把参考寄存器拷进 `dut_data`（方向是 `TO_DUT`，**不会**把 DUT 寄存器推回参考模型），并把 `pmem` 镜像重新 `memcpy` 给参考内存 |

`difftest_raise_intr` 没有接到中断路径上：DUT 和参考模型若各自处理中断（CSR/异常），现在不会同步。

## 7. 当前状态与阻塞项

### 7.1 已经跑通的

参考库修好（§2）+ 起始对齐修好（§4.3）之后，这条链上的每一环都被真实执行过（命令见 §10）：

| 环节 | 实测证据 |
|---|---|
| 能加载 | `python3 ctypes.CDLL(<so>)` 成功，5 个 `difftest_*` 符号地址都能解析 |
| `difftest_init` | 日志里出现参考侧 NEMU 自己的 `[src/memory/paddr.c:52 init_mem] physical memory area [0x80000000, 0x87ffffff]` |
| `difftest_memcpy` | 启动即灌入 1632 字节镜像；参考模型能一路执行到 `putch`/`printf`（`0x8000048c` 之后）说明内存内容确实对上了 |
| `difftest_exec` + `difftest_regcpy` + 逐条比较 | gdb 计数 17 次提交 / 17 次 `difftest_step`，**无一次 mismatch**；修前是第 1 次就报 `sp` 失配 |

### 7.2 还没通的：参考模型自己的设备子系统

修好起始对齐之后，DUT 侧不再报任何失配，剩下的崩溃**全部发生在参考模型内部**，而且根因是同一个：
**`difftest_init()` 只做 `init_mem()` + `init_isa()`，从不初始化设备，但当前 `.config` 把设备编进去了（`CONFIG_DEVICE=y`、`CONFIG_HAS_VGA=y`）。**

| # | 现象 | 位置 | 解释 |
|---|---|---|---|
| A | `SIGSEGV in vga_update_screen()`（挂 gdb 时：第 17 条提交之后） | `nemu/src/device/vga.c:74` ← `device.c:44` ← `cpu-exec.c:149` | `cpu_exec` 每执行一条就 `device_update()`；它按**墙钟**节流（`now - last < 1000000/TIMER_HZ` 就返回），一旦过关就调 `vga_update_screen()`，而它读的 `vgactl_port_base[]` 只有在 `init_vga()` 里才会被赋值 → 空指针 → 段错误 |
| B | `Haddress (0x10000000) is out of bound at pc = 0x8000003c`，紧跟 `check_reg_idx: Assertion 'idx >= 0 && idx < 16' failed`（不挂 gdb 时：跑到 `putch` 才崩，退出码 134） | `nemu/src/device/io/map.c:37` → `nemu/src/isa/riscv32/local-include/reg.h:22` | `0x8000003c` 正是 `putch` 的 `sw a0,0(t0)`（`t0 = 0x10000000`）。参考模型的 IO map 里串口在 `CONFIG_SERIAL_MMIO=0xa00003f8`（x86 风格），**没有** `0x10000000` → Assert；随后 NEMU 的断言处理路径又踩到 `CONFIG_RT_CHECK=y` 的寄存器号检查（`IFDEF(CONFIG_RT_CHECK, assert(idx < 16))`）→ 二次 abort |

> 这也解释了 §4.3 里“提交条数 17 / 31 会变”：A 的触发点由墙钟节流决定，挂不挂 gdb、机器忙不忙都会改变它崩在第几条指令。

方向性建议（**改 NEMU 侧的配置，不要在 simenv 里加特殊判断**）：

| 目标 | 建议 |
|---|---|
| 让参考模型稳定跑完程序 | 参考库编成 **`CONFIG_DEVICE=n`**（连带 `CONFIG_HAS_VGA=n`）：既没有 `device_update()` 的段错误，也不会去查 x86 风格的串口地址。参考模型只该负责“取指—执行—算寄存器” |
| 程序要访问 MMIO（UART / mtime） | 已在 DUT 侧调用 `difftest_skip_ref()`：`mmio_write(0x10000000)` 以及 `Timer.sv` 对 `0x02000000/4c` 的读。参考模型跳过这一次提交。其余设备窗口还没有挂钩 |
| 少噪声 | `CONFIG_RT_CHECK=y` 会让参考模型在脏寄存器号上 abort，而 DUT 侧并不做同样检查；`CONFIG_DIFFTEST_REF_NAME="none"` 建议改成参考库名字，日志里好认 |
| 别影响 PA | `nemu/.config` 就是你跑 PA 的那份，动手前先备份/另存 |

### 7.3 SoC 平台按现有接线不能对拍

SoC 的 `load_image()` 是 `load_flash()`（`src/platform/SoC.cpp:138`），镜像进 FLASH（`0x30000000`）；而 `init_difftest()` 灌给参考模型的是主机侧 `pmem`（`0x80000000`），那块内存在 `init_mem()` 里被清零、并没有放过镜像。两个平台的 `RESET_VECTOR` 都是 `0x80000000`，所以参考模型会从一段空内存开始执行。

要能对拍，得让参考模型拿到真实运行的那份镜像（例如 `difftest_memcpy` 改成灌 FLASH→DRAM 搬运后的内容，或按 DRAM 的最终内容再灌一次）——这是接线设计问题，不是开关能解决的。

## 8. 排障清单

| 现象 | 原因 | 处理 |
|---|---|---|
| 启动日志 `diff_so_file=(null)`，什么都没比 | `DIFF_SO` 指向的文件不存在 → Makefile 的 `$(wildcard ...)` 把 `--diff=` 静默丢了 | 用 `ls -l $(DIFF_SO)` 确认路径；特别注意 `.so` 名（§2.1） |
| `assert(!ref_so_file.empty())` | `DIFFTEST=1` 但没传 `.so` | 传 `DIFF_SO=`/`--diff=` |
| `init_difftest] dlopen failed` / `cannot dynamically load position-independent executable` | 参考库是 PIE（当前 `.config` + `SHARE=1` 的默认产物） | §2.2/§2.3：`TARGET_SHARE`，或 `SHARE=1 LIBS="-lreadline -ldl $(sdl2-config --libs)"` |
| `undefined symbol: SDL_Init`（`python3 -c "import ctypes..."` 等 `RTLD_NOW` 加载器） | 覆盖 `LIBS` 时把 `device/filelist.mk` 的 `sdl2-config --libs` 也丢了；simenv 用 `RTLD_LAZY` 所以“能跑但库不完整” | 覆盖 `LIBS` 时补上 `$(sdl2-config --libs)`（§2.3） |
| `dlsym(difftest_*)` 为 NULL | 编库时没带 `-fvisibility=hidden` 对应的 `__EXPORT`，或根本没套用 `SHARE=1` | `nm -D --defined-only <so> \| grep difftest` 必须恰好 5 个 |
| 首比就错，且差值恰好是“开机前几条” | 复位窗口内已退休若干条，而参考模型从复位状态起步 | §4.3（已修） |
| 程序跑到中途突然 `... is out of bound at pc = ...`，紧跟 `check_reg_idx: Assertion 'idx >= 0 && idx < 16' failed` | 参考模型撞上 MMIO 而它的 IO map 里没有该地址；`CONFIG_RT_CHECK=y` 又在断言处理路径上二次 abort | 串口写和 `mtime` 读已调用 `difftest_skip_ref()`。若是别的设备地址，同样在该访问的 DPI 里调用；或把参考库编成 `CONFIG_DEVICE=n` |
| 随机时刻 `SIGSEGV in vga_update_screen()`（挂 gdb 时来得更早） | 参考模型带着**未初始化**的设备子系统在跑（`difftest_init()` 不调 `init_device()`），`device_update()` 一过墙钟节流就读空指针 | §7.2：`CONFIG_DEVICE=n` / `CONFIG_HAS_VGA=n` |
| 报错里寄存器名奇怪/相邻字段一起坏 | RV32E 与 RV32I 布局不同（16×4 对 32×4） | 参考库必须 `CONFIG_RVE=y` |
| `make` 说“无需做任何事”，跑的还是旧二进制 | 改了 `simenv/include/**` 但没触发重建 | 目标名要写 **绝对路径**（`SIM_BIN` 是绝对路径，写 `build/npc-diff/sim_TopNPC` 会报“没有规则可制作目标”）；必要时 `rm -rf` 对应 `build/<变体>/obj` |
| 忘了当前用的是哪份二进制 | `DIFFTEST=1` → `build/npc-diff/`，不是 `build/npc/` | 跑 `simenv/build/npc-diff/sim_TopNPC`，别拿旧目录里的 |
| `make sim/run` 之后本地多出一个提交 | 该目标会调用 tracer 的 `git_commit` | 只想验证就直接跑二进制：`simenv/build/npc-diff/sim_TopNPC --batch --diff=<so> <image>` |

> 构建入口是 `simenv/Makefile`（Makefile 已从 `npc/` 挪到这里；`npc/` 目录下已无 Makefile）。
> 注意 `simenv/tests/run_smoke.sh` 里仍写的是 `$WB/npc`，与“挪家”后的现状不一致——下次跑回归前要先同步，否则会报找不到目录。

## 9. 代码地图

| 位置 | 职责 |
|---|---|
| `simenv/Makefile` | `DIFFTEST=1` → `-DSIM_DIFFTEST=1` 与 `-diff` 构建目录；`DIFF_SO=` 文件存在时才追加 `--diff=` |
| `simenv/include/simconfig.h` | `SIM_DIFFTEST` 默认 0 |
| `simenv/src/core/config.cpp` | 解析 `-d/--diff`、`-p/--port` |
| `simenv/src/monitor/monitor.cpp` | 复位之后调用 `init_difftest()` |
| `simenv/src/core/observers.cpp` | 观察者顺序：看门狗 → DiffTest → 监视点 → ITRACE |
| `simenv/src/cpu/dut.cpp` | `dlopen`、逐步比对、跳过/脱离 |
| `simenv/src/Simulator.cpp` | `step()` 的沿前/沿后采样；`init_DUT_state()`；`update_DUT_state()` |
| `simenv/include/core/IDut.hpp` | `reset_sequence()` 与 `kResetHoldCycles` |
| `simenv/src/platform/npc.cpp` / `SoC.cpp` | 采样实现（`sample` / `sample_regs`）、镜像装载 |
| `simenv/include/isa.h` | `DUT_data`，必须与 NEMU `CPU_state` 同布局 |
| `nemu/src/cpu/difftest/ref.c` | 参考侧五个导出函数 |
| `nemu/scripts/build.mk` | `SHARE=1` → `-fPIC -fvisibility=hidden -shared` |
| `nemu/src/filelist.mk` | `CONFIG_TARGET_NATIVE_ELF` 时追加 `-pie`（PIE 陷阱的根因） |
| `nemu/src/device/filelist.mk` | `LIBS += $(shell sdl2-config --libs)`：覆盖 `LIBS` 时必须自己补回（§2.3） |
| `nemu/src/cpu/cpu-exec.c:149` | 参考模型每执行一条指令都会调 `device_update()`（§7.2 A 的起点） |

改比对口径时只动 `dut.cpp` 与 `isa.h`。主循环不要再写 `#if SIM_DIFFTEST`：开关只存在于观察者工厂，关掉时工厂返回空指针，`attach_observers()` 会丢掉它。

## 10. 本轮验证记录（可复现）

```console
# 1) 参考库：从“PIE 不可用”到“真 .so”，并补回被覆盖掉的 SDL2
$ make -C nemu SHARE=1 -j && file nemu/build/riscv32-nemu-interpreter-so
   → ELF 64-bit LSB pie executable            → dlopen 拒绝（§2.2）
$ make -C nemu SHARE=1 LIBS="-lreadline -ldl" -j
   → shared object，但 readelf -d 少了 libSDL2；ctypes 报 undefined symbol: SDL_Init
$ make -C nemu SHARE=1 LIBS="-lreadline -ldl $(sdl2-config --libs)" -j
   → ELF 64-bit LSB shared object；readelf -d: libreadline.so.8 / libSDL2-2.0.so.0 / libc.so.6
   → nm -D --defined-only | grep difftest 恰好 5 个
   → python3 ctypes.CDLL(...) 成功，5 个符号地址可解析

# 2) 参考模型单独可用（不经过 simenv，一次性探针）
$ gcc /tmp/dt/refprobe.c -ldl -o /tmp/dt/refprobe
$ /tmp/dt/refprobe <so> <image.bin> 6
   → sizeof(DUT_data)=88；dlsym 四个常用符号非空；memcpy 镜像后从复位态 exec 6 条、
     回读 pc/sp/s0/ra 与镜像反汇编一致

# 3) 差分仿真（npc）——注意目标名要用绝对路径
$ make -C simenv ARCH=riscv32e-npc DIFFTEST=1 \
      /home/passion/ysyx-workbench/simenv/build/npc-diff/sim_TopNPC
$ simenv/build/npc-diff/sim_TopNPC --batch \
      --diff=nemu/build/riscv32-nemu-interpreter-so \
      am-kernels/tests/cpu-tests/build/dummy-riscv32e-npc.bin

  修 §4.3 之前：difftest_step 只被调用 1 次 → Register sp mismatch at pc = 0x8000000c
  修 §4.3 之后：
    - 不带 gdb：一路跑到 putch（pc=0x8000003c）才崩在 map.c:37 + check_reg_idx
    - 带 gdb（断 difftest_step 计数）：17 条提交、无 mismatch，随后 SIGSEGV in vga_update_screen()
      （更早那一轮临时补丁同样无 mismatch，数是 31，差别来自 §7.2 A 的墙钟节流）
```

结论：**DiffTest 的机制已在 npc 上端到端验证通过，起始对齐的缺陷也已修（§4.3）。剩下的都是参考模型侧的事：`difftest_init()` 不初始化设备、串口地址与平台不一致（§7.2），以及 SoC 的镜像来源（§7.3）。**

