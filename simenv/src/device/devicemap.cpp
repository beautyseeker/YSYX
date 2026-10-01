// =============================================================================
// devicemap.cpp —— 设备/存储地址表（T3，设计见 docs/Trace_design.md §6）
// =============================================================================
#include "core/DeviceMap.hpp"

#include <cstddef>

namespace {

const DeviceRegion kDevices[] = {
    // name,    base,        size,          kind,       ascii
    {  "uart",  0x10000000u, 0x00000008u,   DEV_MMIO,   true  },
    {  "clint", 0x10000048u, 0x00001000u,   DEV_MMIO,   false },
    {  "mrom",  0x20000000u, 0x00001000u,   DEV_ROM,    false },
    {  "flash", 0x30000000u, 0x10000000u,   DEV_ROM,    false },
    {  "pmem",  0x80000000u, 0x08000000u,   DEV_RAM,    false },
};
constexpr int kDeviceCount = (int)(sizeof(kDevices) / sizeof(kDevices[0]));

}  // namespace

const DeviceRegion *device_lookup(uint32_t addr) {
    for (int i = 0; i < kDeviceCount; ++i) {
        const DeviceRegion &d = kDevices[i];
        if (addr >= d.base && (uint64_t)addr < (uint64_t)d.base + d.size) {
            return &d;
        }
    }
    return nullptr;   // 未登记（如越界访问）：调用方按"裸地址"打印
}

int device_index(const DeviceRegion *region) {
    if (region == nullptr) {
        return -1;
    }
    return (int)(region - kDevices);
}

const char *dev_kind_name(uint32_t kind) {
    switch (kind) {
        case DEV_MMIO: return "MMIO";
        case DEV_RAM:  return "RAM";
        case DEV_ROM:  return "ROM";
        default:       return "?";
    }
}
