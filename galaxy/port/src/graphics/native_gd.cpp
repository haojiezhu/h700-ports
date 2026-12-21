#include <revolution/gd/GDBase.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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
    GDLObj* list = __GDCurrentDL;
    if (!list || !list->start) GDOverflowed();
    const auto start = reinterpret_cast<std::uintptr_t>(list->start);
    const auto current = reinterpret_cast<std::uintptr_t>(list->ptr);
    const auto end = reinterpret_cast<std::uintptr_t>(list->top);
    const auto padding = (-current) & 31u;
    if (list->length > UINTPTR_MAX - start || end != start + list->length ||
        current < start || current > end || padding > end - current) GDOverflowed();
    if (padding) {
        std::memset(list->ptr, 0, padding);
        list->ptr += padding;
    }
}

void GDFlushCurrToMem() {
    galaxy_gd_check(0);
    // Native GX reads coherent host memory; submission/worker locks publish writes.
}
}
