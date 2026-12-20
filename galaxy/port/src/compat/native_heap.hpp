#pragma once

#include <cstddef>
#include <cstdint>

class JKRHeap;

namespace galaxy::compat {

// Register before publishing a heap. Bounds only expand: a stale span may cost a
// lookup, but must never cause a live game allocation to be passed to host free.
void register_heap_bounds(const JKRHeap* heap, const void* data, std::size_t size) noexcept;
bool may_belong_to_heap(const void* pointer) noexcept;

// Exact spans of the game arenas, which hold only JKR heap memory. At most two,
// registered before the game heaps exist and cleared after they are destroyed.
void register_game_arena(const void* data, std::size_t size) noexcept;
void clear_game_arenas() noexcept;

// Bootstrap and heap-tree changes require quiesced users and one owner thread.
// The caller owns the storage, which must outlive the root heap.
bool configure_heap_arena(void* storage, std::size_t size) noexcept;
bool take_heap_arena(char** storage, std::uint32_t* size) noexcept;
bool reset_heap_arena_configuration() noexcept;

// Routes ordinary new/delete on this thread to the heap (needs petari_scoped_new); no host fallback
// on failure. Threads start outside any scope.
class HeapAllocationScope {
public:
    explicit HeapAllocationScope(JKRHeap* heap) noexcept;
    ~HeapAllocationScope();
    HeapAllocationScope(const HeapAllocationScope&) = delete;
    HeapAllocationScope& operator=(const HeapAllocationScope&) = delete;
private:
    JKRHeap* previous_heap_;
    bool previous_enabled_;
};

// Routes ordinary new to the host allocator, for bookkeeping that must not live in a game heap.
class HostAllocationScope {
public:
    HostAllocationScope() noexcept;
    ~HostAllocationScope();
    HostAllocationScope(const HostAllocationScope&) = delete;
    HostAllocationScope& operator=(const HostAllocationScope&) = delete;
private:
    bool previous_;
};
bool heap_allocation_enabled() noexcept;
void* try_heap_allocate(std::size_t size, int alignment, JKRHeap* heap) noexcept;
void* try_standard_heap_allocate(std::size_t size, int alignment) noexcept;
bool heap_error_handler_enabled() noexcept;
void release_owned_allocation(void* pointer) noexcept;

void heap_report(const char* format, ...) __attribute__((format(printf, 1, 2)));
[[noreturn]] void heap_panic(const char* file, int line, const char* message);

} // namespace galaxy::compat
