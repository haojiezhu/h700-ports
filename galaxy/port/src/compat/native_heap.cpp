#include "compat/native_heap.hpp"
#include "platform/native_threads.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <atomic>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
char* arena_storage;
std::uint32_t arena_size;
std::atomic<std::uintptr_t> heap_begin{UINTPTR_MAX}, heap_end{0};
std::atomic<std::uintptr_t> game_arenas[2][2];

bool in_game_arena(const void* pointer) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    for (const auto& span : game_arenas)
        if (address >= span[0].load(std::memory_order_acquire) && address < span[1].load(std::memory_order_acquire))
            return true;
    return false;
}

// Heap memory outside the game arenas, listed exactly: the bounds above may cover host
// memory, and searching every heap for each host pointer freed is costly.
constexpr std::size_t outside_limit = 64;
std::atomic<std::uintptr_t> outside_spans[outside_limit][2];
std::atomic<std::size_t> outside_count{0};
std::atomic<bool> outside_overflow{false};
std::atomic_flag outside_lock = ATOMIC_FLAG_INIT;

bool in_outside_span(std::uintptr_t begin, std::uintptr_t end) noexcept {
    const auto count = outside_count.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i)
        if (begin >= outside_spans[i][0].load(std::memory_order_relaxed) && end <= outside_spans[i][1].load(std::memory_order_relaxed))
            return true;
    return false;
}

void include_outside_span(std::uintptr_t begin, std::uintptr_t end) noexcept {
    for (const auto& span : game_arenas)
        if (begin >= span[0].load(std::memory_order_acquire) && end <= span[1].load(std::memory_order_acquire)) return;
    while (outside_lock.test_and_set(std::memory_order_acquire)) {}
    if (!in_outside_span(begin, end)) {
        const auto count = outside_count.load(std::memory_order_relaxed);
        if (count == outside_limit) {
            outside_overflow.store(true, std::memory_order_release);
        } else {
            outside_spans[count][0].store(begin, std::memory_order_relaxed);
            outside_spans[count][1].store(end, std::memory_order_relaxed);
            outside_count.store(count + 1, std::memory_order_release);
        }
    }
    outside_lock.clear(std::memory_order_release);
}

void include_heap_span(const void* pointer, std::size_t bytes) noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(pointer);
    const auto end = bytes > UINTPTR_MAX - begin ? UINTPTR_MAX : begin + bytes;
    include_outside_span(begin, end);
    auto lower = heap_begin.load(std::memory_order_relaxed);
    while (begin < lower && !heap_begin.compare_exchange_weak(lower, begin, std::memory_order_release,
                                                            std::memory_order_relaxed)) {}
    auto upper = heap_end.load(std::memory_order_relaxed);
    while (end > upper && !heap_end.compare_exchange_weak(upper, end, std::memory_order_release,
                                                        std::memory_order_relaxed)) {}
}
thread_local bool scoped_allocations;
thread_local bool suppress_heap_errors;

class HeapErrorSuppression {
public:
    HeapErrorSuppression() noexcept : previous_(suppress_heap_errors) { suppress_heap_errors = true; }
    ~HeapErrorSuppression() { suppress_heap_errors = previous_; }
private:
    bool previous_;
};

}

namespace galaxy::compat {
void register_heap_bounds(const JKRHeap* heap, const void* data, std::size_t size) noexcept {
    include_heap_span(heap, sizeof(JKRHeap));
    include_heap_span(data, size);
}

void register_game_arena(const void* data, std::size_t size) noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    for (auto& span : game_arenas) {
        if (span[1].load(std::memory_order_relaxed)) continue;
        span[0].store(begin, std::memory_order_relaxed);
        span[1].store(begin + size, std::memory_order_release);
        return;
    }
    heap_panic(__FILE__, __LINE__, "more than two game arenas");
}

void clear_game_arenas() noexcept {
    for (auto& span : game_arenas) {
        span[1].store(0, std::memory_order_release);
        span[0].store(0, std::memory_order_relaxed);
    }
}

bool may_belong_to_heap(const void* pointer) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    if (in_game_arena(pointer) || in_outside_span(address, address + 1)) return true;
    return outside_overflow.load(std::memory_order_acquire) && address >= heap_begin.load(std::memory_order_acquire) &&
           address < heap_end.load(std::memory_order_acquire);
}

bool configure_heap_arena(void* storage, std::size_t size) noexcept {
    if (!storage || JKRHeap::sRootHeap || arena_storage || size > INT32_MAX) return false;
    const auto address = reinterpret_cast<std::uintptr_t>(storage);
    if (size > UINTPTR_MAX - address) return false;
    const auto padding = (-address) & std::uintptr_t{31};
    if (padding >= size) return false;
    const auto available = (size - padding) & ~std::size_t{31};
    constexpr std::size_t reservation = (sizeof(JKRExpHeap) + 31) & ~std::size_t{31};
    if (available < reservation + sizeof(JKRExpHeap::CMemBlock)) return false;
    arena_storage = static_cast<char*>(storage) + padding;
    arena_size = static_cast<std::uint32_t>(available);
    return true;
}

bool reset_heap_arena_configuration() noexcept {
    if (JKRHeap::sRootHeap) return false;
    arena_storage=nullptr; arena_size=0;
    return true;
}

bool take_heap_arena(char** storage, std::uint32_t* size) noexcept {
    if (!arena_storage || !storage || !size) return false;
    *storage = arena_storage;
    *size = arena_size;
    JKRHeap::mCodeStart = nullptr;
    JKRHeap::mCodeEnd = nullptr;
    JKRHeap::mUserRamStart = arena_storage;
    JKRHeap::mUserRamEnd = arena_storage + arena_size;
    JKRHeap::mMemorySize = arena_size;
    arena_storage = nullptr;
    arena_size = 0;
    return true;
}

HeapAllocationScope::HeapAllocationScope(JKRHeap* heap) noexcept
    : previous_heap_(JKRHeap::sCurrentHeap), previous_enabled_(scoped_allocations) {
    JKRHeap::sCurrentHeap = heap;
    scoped_allocations = true;
}
HeapAllocationScope::~HeapAllocationScope() {
    JKRHeap::sCurrentHeap = previous_heap_;
    scoped_allocations = previous_enabled_;
}
HostAllocationScope::HostAllocationScope() noexcept : previous_(scoped_allocations) { scoped_allocations = false; }
HostAllocationScope::~HostAllocationScope() { scoped_allocations = previous_; }
bool heap_allocation_enabled() noexcept { return scoped_allocations; }

void* try_heap_allocate(std::size_t size, int alignment, JKRHeap* heap) noexcept {
    galaxy::platform::CancellationDeferral cancellation;
    if (size > INT32_MAX || alignment == INT_MIN) return nullptr;
    unsigned value = alignment < 0 ? static_cast<unsigned>(-alignment) : static_cast<unsigned>(alignment);
    if (value && (value & (value - 1))) return nullptr;
    if (value < alignof(std::max_align_t)) value = alignof(std::max_align_t);
    const int native_alignment = alignment < 0 ? -static_cast<int>(value) : static_cast<int>(value);
    try {
        return JKRHeap::alloc(static_cast<u32>(size), native_alignment, heap);
    } catch (...) {
        return nullptr;
    }
}

void* try_standard_heap_allocate(std::size_t size, int alignment) noexcept {
    HeapErrorSuppression suppression;
    return try_heap_allocate(size, alignment, nullptr);
}

bool heap_error_handler_enabled() noexcept { return !suppress_heap_errors; }

void release_owned_allocation(void* pointer) noexcept {
    galaxy::platform::CancellationDeferral cancellation;
    if (!pointer) return;
    if (may_belong_to_heap(pointer)) {
        if (auto* heap = JKRHeap::findFromRoot(pointer)) {
            heap->free(pointer);
            return;
        }
        // Like JKRHeap::free: arena memory no live heap owns went with its heap
        // during teardown. Heap bounds are conservative and may cover host memory.
        if (in_game_arena(pointer)) return;
    }
    std::free(pointer);
}

void heap_report(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
}
[[noreturn]] void heap_panic(const char* file, int line, const char* message) {
    std::fprintf(stderr, "Petari heap failure at %s:%d: %s\n", file, line, message);
    std::abort();
}
} // namespace galaxy::compat

JKRHeap* JKRHeap::sGameHeap;
void JKRHeap::destroy() { do_destroy(); }
s32 JKRHeap::resize(void* pointer, u32 size, JKRHeap* heap) {
    if (!heap) heap = findFromRoot(pointer);
    return heap ? heap->do_resize(pointer, size) : -1;
}
s32 JKRHeap::getSize(void* pointer, JKRHeap* heap) {
    if (!heap) heap = findFromRoot(pointer);
    return heap ? heap->do_getSize(pointer) : -1;
}
void JKRHeap::fillMemory(void* pointer, u32 size, u8 value) { std::memset(pointer, value, size); }
void JKRHeap::fillMemory(u8* pointer, u32 size, u8 value) { std::memset(pointer, value, size); }
bool JKRHeap::checkMemoryFilled(void* pointer, u32 size, u8 value) {
    const auto* bytes = static_cast<const u8*>(pointer);
    for (u32 i = 0; i < size; ++i) if (bytes[i] != value) return false;
    return true;
}
bool JKRHeap::checkMemoryFilled(u8* pointer, u32 size, u8 value) {
    return checkMemoryFilled(static_cast<void*>(pointer), size, value);
}

void* operator new(std::size_t size, int alignment) noexcept {
    return galaxy::compat::try_heap_allocate(size, alignment, nullptr);
}
void* operator new(std::size_t size, JKRHeap* heap) noexcept {
    return galaxy::compat::try_heap_allocate(size, 0, heap);
}
void* operator new(std::size_t size, JKRHeap* heap, int alignment) noexcept {
    return galaxy::compat::try_heap_allocate(size, alignment, heap);
}
void* operator new[](std::size_t size, int alignment) noexcept {
    return galaxy::compat::try_heap_allocate(size, alignment, nullptr);
}
void* operator new[](std::size_t size, JKRHeap* heap, int alignment) noexcept {
    return galaxy::compat::try_heap_allocate(size, alignment, heap);
}
void operator delete(void* pointer, int) noexcept { JKRHeap::free(pointer, nullptr); }
void operator delete(void* pointer, JKRHeap* heap) noexcept { JKRHeap::free(pointer, heap); }
void operator delete(void* pointer, JKRHeap* heap, int) noexcept { JKRHeap::free(pointer, heap); }
void operator delete[](void* pointer, int) noexcept { JKRHeap::free(pointer, nullptr); }
void operator delete[](void* pointer, JKRHeap* heap, int) noexcept { JKRHeap::free(pointer, heap); }

namespace {
void* allocate_aligned_heap(std::size_t size, std::align_val_t type_alignment, JKRHeap* heap, int alignment) noexcept {
    if (alignment == INT_MIN) return nullptr;
    std::size_t requested = alignment < 0 ? -alignment : alignment;
    if (requested && (requested & (requested - 1))) return nullptr;
    if (requested < static_cast<std::size_t>(type_alignment)) requested = static_cast<std::size_t>(type_alignment);
    if (requested > INT_MAX) return nullptr;
    const int effective = alignment < 0 ? -static_cast<int>(requested) : static_cast<int>(requested);
    return galaxy::compat::try_heap_allocate(size, effective, heap);
}
}
void* operator new(std::size_t size, std::align_val_t type_alignment, int alignment) noexcept {
    return allocate_aligned_heap(size, type_alignment, nullptr, alignment);
}
void operator delete(void* pointer, std::align_val_t, int alignment) noexcept { JKRHeap::free(pointer, nullptr); }
void* operator new(std::size_t size, std::align_val_t type_alignment, JKRHeap* heap) noexcept {
    return allocate_aligned_heap(size, type_alignment, heap, 0);
}
void operator delete(void* pointer, std::align_val_t, JKRHeap* heap) noexcept { JKRHeap::free(pointer, heap); }
void* operator new(std::size_t size, std::align_val_t type_alignment, JKRHeap* heap, int alignment) noexcept {
    return allocate_aligned_heap(size, type_alignment, heap, alignment);
}
void operator delete(void* pointer, std::align_val_t, JKRHeap* heap, int alignment) noexcept { JKRHeap::free(pointer, heap); }
void* operator new[](std::size_t size, std::align_val_t type_alignment, int alignment) noexcept {
    return allocate_aligned_heap(size, type_alignment, nullptr, alignment);
}
void operator delete[](void* pointer, std::align_val_t, int alignment) noexcept { JKRHeap::free(pointer, nullptr); }
void* operator new[](std::size_t size, std::align_val_t type_alignment, JKRHeap* heap, int alignment) noexcept {
    return allocate_aligned_heap(size, type_alignment, heap, alignment);
}
void operator delete[](void* pointer, std::align_val_t, JKRHeap* heap, int alignment) noexcept { JKRHeap::free(pointer, heap); }
