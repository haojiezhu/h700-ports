#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <revolution/mem/allocator.h>
#include <revolution/mem/expHeap.h>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
void workspace() {
    alignas(32) std::array<unsigned char, 65536 + 64> storage;
    for (unsigned repeat = 0; repeat < 12; ++repeat) {
        storage.fill(0xa5);
        auto *heap = MEMCreateExpHeapEx(storage.data() + 1, 65536, 5);
        require(heap && reinterpret_cast<std::uintptr_t>(heap) % alignof(MEMiHeapHead) == 0,
                "native workspace header alignment");
        const auto capacity = MEMGetAllocatableSizeForExpHeapEx(heap, 8);
        require(capacity > 64000, "workspace capacity");
        auto *a = static_cast<unsigned char *>(MEMAllocFromExpHeapEx(heap, 3, 4));
        auto *b = static_cast<unsigned char *>(MEMAllocFromExpHeapEx(heap, 71, 64));
        auto *c = static_cast<unsigned char *>(MEMAllocFromExpHeapEx(heap, 17, -32));
        require(a && b && c && reinterpret_cast<std::uintptr_t>(a) % alignof(MEMiExpHeapMBlockHead) == 0 &&
                    reinterpret_cast<std::uintptr_t>(b) % 64 == 0 &&
                    reinterpret_cast<std::uintptr_t>(c) % 32 == 0,
                "head/tail and native block alignment");
        require(std::all_of(a, a + 3, [](auto n) { return n == 0; }) &&
                    std::all_of(b, b + 71, [](auto n) { return n == 0; }),
                "SDK zero-fill option");
        std::memset(a, 0x12, 3);
        std::memset(b, 0x34, 71);
        std::memset(c, 0x56, 17);
        MEMFreeToExpHeap(heap, b);
        MEMFreeToExpHeap(heap, a);
        MEMFreeToExpHeap(heap, c);
        require(MEMGetAllocatableSizeForExpHeapEx(heap, 8) == capacity,
                "fragment coalescing restores entire workspace");
        MEMAllocator allocator;
        MEMInitAllocatorForExpHeap(&allocator, heap, -32);
        auto *delegated = MEMAllocFromAllocator(&allocator, 31);
        require(delegated && reinterpret_cast<std::uintptr_t>(delegated) % 32 == 0,
                "actual allocator dispatch");
        MEMFreeToAllocator(&allocator, delegated);
        void *parent = MEMAllocFromExpHeapEx(heap, 8192, 32);
        require(parent, "nested workspace allocation");
        auto *child = MEMCreateExpHeapEx(parent, 8192, 1);
        require(child && heap->childList.num == 1, "nested heap registration");
        const auto child_capacity = MEMGetAllocatableSizeForExpHeapEx(child, 8);
        auto *full = MEMAllocFromExpHeapEx(child, child_capacity, 8);
        require(full && !MEMAllocFromExpHeapEx(child, 1, 8),
                "largest reported allocation fits and exhaustion fails");
        MEMFreeToExpHeap(child, full);
        MEMDestroyExpHeap(child);
        require(heap->childList.num == 0, "nested heap unregistration");
        MEMFreeToExpHeap(heap, parent);
        require(MEMGetAllocatableSizeForExpHeapEx(heap, 8) == capacity, "nested teardown restores parent");
        require(!MEMAllocFromExpHeapEx(heap, UINT32_MAX, 8) && !MEMAllocFromExpHeapEx(heap, 32, 3),
                "invalid size/alignment rejected");
        require(MEMDestroyExpHeap(heap) == heap && storage[0] == 0xa5 && storage[65537] == 0xa5,
                "caller workspace boundaries preserved");
    }
    auto original = storage;
    require(!MEMCreateExpHeapEx(storage.data(), 16, 0) && storage == original,
            "short workspace leaves input unchanged");
}
void concurrent() {
    alignas(32) std::array<unsigned char, 65536> storage{};
    auto *heap = MEMCreateExpHeapEx(storage.data(), storage.size(), 5);
    require(heap, "concurrent heap");
    const auto capacity = MEMGetAllocatableSizeForExpHeapEx(heap, 8);
    std::vector<std::thread> workers;
    for (unsigned thread = 0; thread < 4; ++thread)
        workers.emplace_back([=] {
            for (unsigned i = 0; i < 250; ++i) {
                const unsigned count = 1 + (i % 99);
                auto *p = static_cast<unsigned char *>(MEMAllocFromExpHeapEx(heap, count, 32));
                require(p, "locked heap allocation");
                std::memset(p, thread + 1, count);
                require(std::all_of(p, p + count, [=](auto n) { return n == thread + 1; }),
                        "concurrent allocations stay disjoint");
                MEMFreeToExpHeap(heap, p);
            }
        });
    for (auto &worker : workers)
        worker.join();
    require(MEMGetAllocatableSizeForExpHeapEx(heap, 8) == capacity, "concurrent free restores capacity");
    MEMDestroyExpHeap(heap);
}
}
int main() {
    try {
        workspace();
        concurrent();
        std::cout << "native MEM heaps: workspace bounds, alignment, head/tail, nesting, reuse and "
                     "concurrency passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
