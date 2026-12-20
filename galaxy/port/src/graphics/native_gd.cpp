#include <revolution/gd/GDBase.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
__thread GDLObj* galaxy_gd_current = nullptr;

void GDOverflowed() {
    std::fputs("Petari GD display-list bounds exceeded\n", stderr);
    std::abort();
}

void galaxy_gd_check(u32 size) {
    const auto* list = __GDCurrentDL;
    if (!list || !list->start) GDOverflowed();
    const auto start = reinterpret_cast<std::uintptr_t>(list->start);
    const auto current = reinterpret_cast<std::uintptr_t>(list->ptr);
    const auto end = reinterpret_cast<std::uintptr_t>(list->top);
    if (list->length > UINTPTR_MAX - start || end != start + list->length ||
        current < start || current > end || size > end - current) GDOverflowed();
}

void GDInitGDLObj(GDLObj* list, void* start, u32 length) {
    if (!list || !start || length > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(start)) GDOverflowed();
    list->start = static_cast<u8*>(start);
    list->ptr = list->start;
    list->top = list->start + length;
    list->length = length;
}

void galaxy_gd_set_offset(u32 offset) {
    galaxy_gd_check(0);
    if (offset > __GDCurrentDL->length) GDOverflowed();
    __GDCurrentDL->ptr = __GDCurrentDL->start + offset;
}

void GDPadCurr32() {
    galaxy_gd_check(0);
    const auto padding = (-reinterpret_cast<std::uintptr_t>(__GDCurrentDL->ptr)) & 31u;
    galaxy_gd_check(static_cast<u32>(padding));
    for (std::size_t i = 0; i < padding; ++i) __GDWrite(0);
}

void GDFlushCurrToMem() {
    galaxy_gd_check(0);
    // Native GX reads coherent host memory; GPU upload occurs on submission.
    std::atomic_thread_fence(std::memory_order_release);
}
}
