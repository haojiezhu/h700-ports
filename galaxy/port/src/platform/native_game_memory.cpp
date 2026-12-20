#include "platform/native_game_memory.hpp"
#include "platform/native_aralt.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <climits>
#include <mutex>

namespace {
std::mutex arena_mutex;
std::uintptr_t primary_begin, primary_end, secondary_begin, secondary_end, secondary_hi;
bool roots_created;

bool range(void* data, std::size_t size, std::uintptr_t& begin, std::uintptr_t& end) {
    begin = reinterpret_cast<std::uintptr_t>(data);
    if (!begin || size > INT32_MAX || size > UINTPTR_MAX - begin) return false;
    const auto padding = (-begin) & std::uintptr_t{31};
    if (padding >= size) return false;
    begin += padding;
    end = begin + ((size - padding) & ~std::size_t{31});
    return end > begin;
}
[[noreturn]] void invalid(const char* message) {
    galaxy::compat::heap_panic(__FILE__, __LINE__, message);
}
}

namespace galaxy::platform {
bool configure_game_arenas(void* primary, std::size_t primary_size,
                           void* secondary, std::size_t secondary_size) noexcept {
    std::lock_guard<std::mutex> lock(arena_mutex);
    if (secondary_begin || roots_created || JKRHeap::sRootHeap) return false;
    std::uintptr_t first, first_end, second, second_end;
    if (!range(primary,primary_size,first,first_end) || !range(secondary,secondary_size,second,second_end) ||
        (first < second_end && second < first_end)) return false;
    constexpr auto heap_reservation = (sizeof(JKRExpHeap)+31)&~std::size_t{31};
    if (second_end-second < reserved_aram_bytes + heap_reservation + sizeof(JKRExpHeap::CMemBlock)) return false;
    if (!galaxy::compat::configure_heap_arena(primary,primary_size)) return false;
    galaxy::compat::register_game_arena(primary,primary_size);
    galaxy::compat::register_game_arena(secondary,secondary_size);
    primary_begin=first; primary_end=first_end;
    secondary_begin=second; secondary_end=second_end; secondary_hi=second_end;
    return true;
}

bool release_game_arenas() noexcept {
    std::lock_guard<std::mutex> lock(arena_mutex);
    if (JKRHeap::sRootHeap) return false;
    if (!galaxy::compat::reset_heap_arena_configuration()) return false;
    galaxy::compat::clear_game_arenas();
    reset_aram_service();
    JKRHeap::setAltAramStartAdr(nullptr);
    primary_begin=primary_end=secondary_begin=secondary_end=secondary_hi=0; roots_created=false;
    return true;
}

GameArenaSpans game_arena_spans() noexcept {
    std::lock_guard<std::mutex> lock(arena_mutex);
    return {primary_begin, primary_end, secondary_begin, secondary_end};
}

JKRExpHeap* create_game_root_heaps() {
    std::lock_guard<std::mutex> lock(arena_mutex);
    if (!secondary_begin || roots_created || JKRHeap::sRootHeap) invalid("game arenas not ready for bootstrap");
    const auto graphics_begin=secondary_begin+reserved_aram_bytes;
    const auto graphics_end=secondary_hi;
    constexpr auto heap_reservation=(sizeof(JKRExpHeap)+31)&~std::size_t{31};
    if (graphics_end<graphics_begin || graphics_end-graphics_begin<heap_reservation+sizeof(JKRExpHeap::CMemBlock))
        invalid("secondary arena too small for game heaps");
    auto* root=JKRExpHeap::createRoot(1,true);
    if (!root) invalid("primary root construction failed");
    auto* graphics=JKRExpHeap::create(reinterpret_cast<void*>(graphics_begin),
        static_cast<u32>(graphics_end-graphics_begin),root,true);
    if (!graphics) invalid("secondary root construction failed");
    secondary_hi=graphics_begin;
    JKRHeap::setAltAramStartAdr(reinterpret_cast<void*>(secondary_begin));
    root->becomeCurrentHeap();
    roots_created=true;
    return graphics;
}
}

extern "C" {
void* OSGetMEM2ArenaLo() {
    std::lock_guard<std::mutex> lock(arena_mutex);
    return reinterpret_cast<void*>(secondary_begin);
}
void* OSGetMEM2ArenaHi() {
    std::lock_guard<std::mutex> lock(arena_mutex);
    return reinterpret_cast<void*>(secondary_hi);
}
void OSSetMEM2ArenaHi(void* high) {
    std::lock_guard<std::mutex> lock(arena_mutex);
    const auto value=reinterpret_cast<std::uintptr_t>(high);
    if (!secondary_begin || roots_created || value<secondary_begin || value>secondary_end)
        invalid("invalid secondary arena bound");
    secondary_hi=value;
}
}
