#pragma once
// =============================================================================
// 设备/存储地址表（T3，设计见 docs/Trace_design.md §6）
// -----------------------------------------------------------------------------
// 一份表，三个用途：
//   ① DTRACE 的 `Dev#<idx> <name>@<base>`（不在代码里硬编码名字/基址）；
//   ② MTRACE 标注访存落在哪个区域（设备访存 vs 普通内存）；
//   ③ 将来若要把"落进设备区间就自动 difftest_skip_ref()"做成数据驱动，判定依据也是它。
// **本表只描述地址归属，不改变任何行为**（决策 #8：暂不替换 RTL 里显式的 skip_ref 调用）。
// =============================================================================

#include <cstdint>

// 区域类型（用于打印与将来的 skip 判定；v1 只做打印）
enum DevKind : uint32_t {
    DEV_MMIO = 0,   // 寄存器型外设：读写有副作用
    DEV_RAM  = 1,   // 可读写主存
    DEV_ROM  = 2,   // 只读存储（MROM / FLASH）
};

struct DeviceRegion {
    const char *name;   // "uart"
    uint32_t    base;   // 0x10000000
    uint32_t    size;   // 0x8
    uint32_t    kind;   // DevKind
    bool        ascii;  // 写数据按 ASCII 解码（只给 uart：§3.2 的 `byte='a'`）
};

// 命中查表：区间**互不重叠**（已按 RTL 的实际解码对齐），首个命中即答案；未命中返回 nullptr。
const DeviceRegion *device_lookup(uint32_t addr);

// 表内稳定序号（= 表行号）：DTRACE 的 `Dev#<idx>`。region 必须来自 device_lookup()。
int device_index(const DeviceRegion *region);

// 区域类型名（打印用）
const char *dev_kind_name(uint32_t kind);
