#pragma once

#include <atomic>
#include <cstddef>

namespace galaxy::platform {
using CpuWriteReport = void (*)(const void*, std::size_t);
// Installed by the native GX layer; receives every game cache store/flush range,
// which the game issues after CPU writes that GX will read.
inline std::atomic<CpuWriteReport> cpu_write_report{nullptr};
}
