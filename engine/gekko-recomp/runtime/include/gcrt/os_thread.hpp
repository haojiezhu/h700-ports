// The guest OS's thread list, read from guest RAM (Dolphin OS / Revolution OS OSThread layout,
// as in the SDK's os.h and the decompilations). Call on the guest thread (safepoints and
// scheduled events), where no guest code runs concurrently; the list may still be caught
// mid-update, so every read is range- and alignment-checked and the walks are bounded.
#pragma once

#include "gcrt/runtime.hpp"

#include <cstdint>

namespace gcrt::os_thread {

constexpr std::uint32_t kActiveQueueHead = 0x800000DCu;   // __OSActiveThreadQueue.head
constexpr std::uint32_t kContextR1 = 0x004;               // OSContext.gpr[1]
constexpr std::uint32_t kState = 0x2C8;                   // u16
constexpr std::uint32_t kPriority = 0x2D0;
constexpr std::uint32_t kQueue = 0x2DC;                   // the queue it waits on
constexpr std::uint32_t kActiveNext = 0x2FC;              // linkActive.next
constexpr std::uint32_t kSize = 0x318;
constexpr std::uint16_t kWaiting = 4;                     // OS_THREAD_STATE_WAITING
constexpr int kMaxThreads = 32;

// Main RAM (MEM1), where the OS keeps its thread list.
inline bool in_ram(std::uint32_t a, std::uint32_t size = 4) {
    return (a & 3) == 0 && a >= 0x80000000u && a <= 0x81800000u - size;
}

// Calls fn(thread) for each waiting thread.
template <class Fn>
void each_waiting(Fn&& fn) {
    std::uint32_t t = read32(kActiveQueueHead);
    for (int n = 0; n < kMaxThreads && in_ram(t, kSize); ++n, t = read32(t + kActiveNext))
        if (read16(t + kState) == kWaiting) fn(t);
}

// The return address in the stack frame `depth` back-chain links above the thread's saved
// stack pointer (the LR save word at frame + 4), or 0.
inline std::uint32_t return_address(std::uint32_t thread, int depth) {
    std::uint32_t sp = read32(thread + kContextR1);
    for (int d = 0; d < depth; ++d) {
        if (!in_ram(sp)) return 0;
        sp = read32(sp);
    }
    return in_ram(sp, 8) ? read32(sp + 4) : 0;
}

} // namespace gcrt::os_thread
