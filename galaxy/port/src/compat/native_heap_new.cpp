#include "compat/native_heap.hpp"
#include "platform/native_threads.hpp"
#include <JSystem/JKernel/JKRHeap.hpp>
#include <climits>
#include <cstdlib>
#include <new>

namespace {
void* allocate(std::size_t size, std::size_t alignment) {
    galaxy::platform::CancellationDeferral cancellation;
    for (;;) {
        void* result = nullptr;
        if (galaxy::compat::heap_allocation_enabled()) {
            if (alignment <= INT_MAX) result = galaxy::compat::try_standard_heap_allocate(size, static_cast<int>(alignment));
        } else if (alignment <= alignof(std::max_align_t)) {
            result = std::malloc(size ? size : 1);
        } else if (alignment && !(alignment & (alignment - 1))) {
            if (posix_memalign(&result, alignment, size ? size : 1)) result = nullptr;
        }
        if (result) return result;
        const auto handler = std::get_new_handler();
        if (!handler) throw std::bad_alloc();
        handler();
    }
}
void release(void* pointer) noexcept { galaxy::compat::release_owned_allocation(pointer); }
}

void* operator new(std::size_t size) { return allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new[](std::size_t size) { return allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new(std::size_t size, std::align_val_t alignment) { return allocate(size, static_cast<std::size_t>(alignment)); }
void* operator new[](std::size_t size, std::align_val_t alignment) { return allocate(size, static_cast<std::size_t>(alignment)); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { try { return ::operator new(size); } catch (...) { return nullptr; } }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { try { return ::operator new[](size); } catch (...) { return nullptr; } }
void* operator new(std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept { try { return ::operator new(size, a); } catch (...) { return nullptr; } }
void* operator new[](std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept { try { return ::operator new[](size, a); } catch (...) { return nullptr; } }
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, std::size_t) noexcept { release(p); }
void operator delete[](void* p, std::size_t) noexcept { release(p); }
void operator delete(void* p, std::align_val_t) noexcept { release(p); }
void operator delete[](void* p, std::align_val_t) noexcept { release(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { release(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { release(p); }
