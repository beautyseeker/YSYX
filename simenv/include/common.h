// npc/csrc/sdb/common.h
#ifndef __COMMON_H__
#define __COMMON_H__

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <inttypes.h>
// 仿真器编译期配置（开关/地址空间/ISA 参数）。
// NPC/SoC 仿真器的行为（详见 README §5）。
#include "simconfig.h"

// utils.h
#define ANSI_FG_BLACK   "\33[1;30m"
#define ANSI_FG_RED     "\33[1;31m"
#define ANSI_FG_GREEN   "\33[1;32m"
#define ANSI_FG_YELLOW  "\33[1;33m"
#define ANSI_FG_BLUE    "\33[1;34m"
#define ANSI_FG_MAGENTA "\33[1;35m"
#define ANSI_FG_CYAN    "\33[1;36m"
#define ANSI_FG_WHITE   "\33[1;37m"
#define ANSI_BG_BLACK   "\33[1;40m"
#define ANSI_BG_RED     "\33[1;41m"
#define ANSI_BG_GREEN   "\33[1;42m"
#define ANSI_BG_YELLOW  "\33[1;43m"
#define ANSI_BG_BLUE    "\33[1;44m"
#define ANSI_BG_MAGENTA "\33[1;45m"
#define ANSI_BG_CYAN    "\33[1;46m"
#define ANSI_BG_WHITE   "\33[1;47m"
#define ANSI_NONE       "\33[0m"

#define ANSI_FMT(str, fmt) fmt str ANSI_NONE


#define _Log(...) \
    printf(__VA_ARGS__);


// memory.h（地址空间由 simconfig.h 的 SIM_MBASE/SIM_MSIZE 决定，不再跟 NEMU 走）
#define PMEM_LEFT  ((paddr_t)SIM_MBASE)
#define PMEM_RIGHT ((paddr_t)SIM_MBASE + SIM_MSIZE - 1)
#define RESET_VECTOR (PMEM_LEFT + SIM_PC_RESET_OFFSET)


// Log.h
#define Log(format, ...) \
    _Log(ANSI_FMT("[%s:%d %s] " format, ANSI_FG_BLUE) "\n", \
        __FILE__, __LINE__, __func__, ## __VA_ARGS__)

#define Trace(type, color,format, ...) \
    _Log(ANSI_FMT("[%s] " format, color) "\n", \
         type, ## __VA_ARGS__)

#define Assert(cond, format, ...) \
  do { \
    if (!(cond)) { \
      fflush(stdout); \
      fprintf(stderr, ANSI_FMT(format, ANSI_FG_RED) "\n", ##  __VA_ARGS__); \
      assert(cond); \
    } \
  } while (0)

#define panic(format, ...) Assert(0, format, ## __VA_ARGS__)

#define TODO() panic("please implement me")

#define CHECK_AND_RETURN(cond, fmt, ...) \
  do { \
    if (cond) { \
      printf(ANSI_FMT(fmt, ANSI_FG_RED) "\n", ##__VA_ARGS__); \
      return; \
    } \
  } while (0)

#include <string.h>

// macros.h
#define str_temp(x) #x
#define str(x) str_temp(x)

// strlen() for string constant
#define STRLEN(CONST_STR) (sizeof(CONST_STR) - 1)

// calculate the length of an array
#define ARRLEN(arr) (int)(sizeof(arr) / sizeof(arr[0]))

// macro concatenation
#define concat_temp(x, y) x ## y
#define concat(x, y) concat_temp(x, y)
#define concat3(x, y, z) concat(concat(x, y), z)
#define concat4(x, y, z, w) concat3(concat(x, y), z, w)
#define concat5(x, y, z, v, w) concat4(concat(x, y), z, v, w)

// =============================================================================
// ⚠ 使用约定（本项目，S1 起）：判「开关是否打开」只允许 IFONE / IFZERO / #if
// -----------------------------------------------------------------------------
// 本项目的编译期开关全部显式定义为 0 或 1（见 simconfig.h 与 npc/Makefile），
// 因此每个开关**永远处于「已定义」状态**（关掉时也是 -DSIM_XXX=0）。所以：
//   ✅ 推荐 #if SIM_XXX / #if !SIM_XXX   （配合 -Wundef，宏名拼错会编译告警）
//   ✅ 允许 IFONE(SIM_XXX, 开分支) / IFZERO(SIM_XXX, 关分支)  —— 判 ==1 / ==0
//   ❌ 禁用 IFDEF / IFNDEF / MUXDEF / MUXNDEF / ISDEF / ISNDEF / isdef()
//          —— 它们判的是「是否定义」，在本项目里恒为真
// 禁用原因（三条都可自证）：
//   1) 开关恒「已定义」→ IFDEF/MUXDEF 在本项目里**恒真**：`make ITRACE=0` 会无声失效
//      （自证：`gcc -DSIM_ITRACE=0` 时 ISDEF(SIM_ITRACE) 仍是 1，IFDEF 分支照旧保留）。
//      NEMU 那边之所以成立，是因为它的 Kconfig 只把打开的项写进 autoconf.h、关闭的项不写
//      （如 nemu/include/generated/autoconf.h 里并没有 CONFIG_ITRACE）；simenv 不是这个模型。
//   2) MUXDEF 靠宏拼接（__P_DEF_* + CHOOSE2nd）判定：宏名拼错会被当成「未定义」而**静默
//      走 else 分支**，-Wundef 管不到；`#if SIM_XXX` 则会被 -Wundef 直接点出来
//      （这正是 README §5.1(b)「幽灵开关」事故的同一根因）。
//   3) MUXDEF(m, X, Y) 的 X/Y 里若出现顶层逗号会破坏判定（MUX_WITH_COMMA 名字的由来）。
// 这几个宏仍保留在此，是给「表达式位置选值」用的，例如：
//   const char *s = IFONE(SIM_ITRACE, "y", "n");     // 比 #if 需要写两遍更省事
// 但**新增/改动的代码不要再用 ❌ 那一排**。
// =============================================================================

// macro testing
// See https://stackoverflow.com/questions/26099745/test-if-preprocessor-symbol-is-defined-inside-macro
#define CHOOSE2nd(a, b, ...) b
#define MUX_WITH_COMMA(contain_comma, a, b) CHOOSE2nd(contain_comma a, b)
#define MUX_MACRO_PROPERTY(p, macro, a, b) MUX_WITH_COMMA(concat(p, macro), a, b)
// define placeholders for some property
#define __P_DEF_0  X,
#define __P_DEF_1  X,
#define __P_ONE_1  X,
#define __P_ZERO_0 X,
// define some selection functions based on the properties of BOOLEAN macro
#define MUXDEF(macro, X, Y)  MUX_MACRO_PROPERTY(__P_DEF_, macro, X, Y)      // [禁用] 判「是否定义」，见上方约定
#define MUXNDEF(macro, X, Y) MUX_MACRO_PROPERTY(__P_DEF_, macro, Y, X)      // [禁用] 判「是否定义」，见上方约定
#define MUXONE(macro, X, Y)  MUX_MACRO_PROPERTY(__P_ONE_, macro, X, Y)      // [允许] 判 ==1
#define MUXZERO(macro, X, Y) MUX_MACRO_PROPERTY(__P_ZERO_,macro, X, Y)      // [允许] 判 ==0

// test if a boolean macro is defined
#define ISDEF(macro) MUXDEF(macro, 1, 0)                                    // [禁用] 判「是否定义」，见上方约定
// test if a boolean macro is undefined
#define ISNDEF(macro) MUXNDEF(macro, 1, 0)                                  // [禁用] 判「是否定义」，见上方约定
// test if a boolean macro is defined to 1
#define ISONE(macro) MUXONE(macro, 1, 0)                                    // [允许] 判 ==1
// test if a boolean macro is defined to 0
#define ISZERO(macro) MUXZERO(macro, 1, 0)                                  // [允许] 判 ==0
// test if a macro of ANY type is defined
// NOTE1: it ONLY works inside a function, since it calls `strcmp()`
// NOTE2: macros defined to themselves (#define A A) will get wrong results
#define isdef(macro) (strcmp("" #macro, "" str(macro)) != 0)                // [禁用] 判「是否定义」，见上方约定

// simplification for conditional compilation
#define __IGNORE(...)
#define __KEEP(...) __VA_ARGS__
// keep the code if a boolean macro is defined
#define IFDEF(macro, ...) MUXDEF(macro, __KEEP, __IGNORE)(__VA_ARGS__)      // [禁用] 判「是否定义」，见上方约定
// keep the code if a boolean macro is undefined
#define IFNDEF(macro, ...) MUXNDEF(macro, __KEEP, __IGNORE)(__VA_ARGS__)    // [禁用] 判「是否定义」，见上方约定
// keep the code if a boolean macro is defined to 1
#define IFONE(macro, ...) MUXONE(macro, __KEEP, __IGNORE)(__VA_ARGS__)      // [允许] 判 ==1
// keep the code if a boolean macro is defined to 0
#define IFZERO(macro, ...) MUXZERO(macro, __KEEP, __IGNORE)(__VA_ARGS__)    // [允许] 判 ==0

// functional-programming-like macro (X-macro)
// apply the function `f` to each element in the container `c`
// NOTE1: `c` should be defined as a list like:
//   f(a0) f(a1) f(a2) ...
// NOTE2: each element in the container can be a tuple
#define MAP(c, f) c(f)

#define BITMASK(bits) ((1ull << (bits)) - 1)
#define BITS(x, hi, lo) (((x) >> (lo)) & BITMASK((hi) - (lo) + 1)) // similar to x[hi:lo] in verilog
#define SEXT(x, len) ({ struct { int64_t n : len; } __x = { .n = x }; (uint64_t)__x.n; })

#define ROUNDUP(a, sz)   ((((uintptr_t)a) + (sz) - 1) & ~((sz) - 1))
#define ROUNDDOWN(a, sz) ((((uintptr_t)a)) & ~((sz) - 1))

#define PG_ALIGN __attribute((aligned(4096)))

#if !defined(likely)
#define likely(cond)   __builtin_expect(cond, 1)
#define unlikely(cond) __builtin_expect(cond, 0)
#endif

// for AM IOE
#define io_read(reg) \
  ({ reg##_T __io_param; \
    ioe_read(reg, &__io_param); \
    __io_param; })

#define io_write(reg, ...) \
  ({ reg##_T __io_param = (reg##_T) { __VA_ARGS__ }; \
    ioe_write(reg, &__io_param); })


// common.h
// pmem 越过 4GB 时物理地址需要 64 位（当前两平台都是 0x80000000 + 128MB，不会触发）
#if (SIM_MBASE + SIM_MSIZE) > 0x100000000ull
#define PMEM64 1
#else
#define PMEM64 0
#endif

#if SIM_ISA64
typedef uint64_t word_t;
typedef int64_t  sword_t;
#define FMT_WORD "0x%016" PRIx64
#else
typedef uint32_t word_t;
typedef int32_t  sword_t;
#define FMT_WORD "0x%08" PRIx32
#endif

typedef word_t vaddr_t;
#if PMEM64
typedef uint64_t paddr_t;
#define FMT_PADDR "0x%016" PRIx64
#else
typedef uint32_t paddr_t;
#define FMT_PADDR "0x%08" PRIx32
#endif
typedef uint16_t ioaddr_t;


#endif
