#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
void require(bool condition, const char* reason) {
    if (!condition) { std::fprintf(stderr, "Solid heap check failed: %s\n", reason); std::abort(); }
}
struct Allocation { u8* data; unsigned size; u8 value; };
struct Node : JKRDisposer {
    static unsigned alive;
    Node() { ++alive; }
    ~Node() override { --alive; }
};
unsigned Node::alive = 0;
unsigned errors = 0;
void returning_error(void*, u32, int) { ++errors; }
void allocations(JKRSolidHeap* heap) {
    const auto initial = heap->getTotalFreeSize();
    std::array<Allocation, 256> live{};
    unsigned count = 0;
    for (unsigned i = 0; i < live.size(); ++i) {
        const unsigned size = 1 + i * 31 % 79;
        const unsigned alignment = 1u << (i % 9);
        auto* memory = static_cast<u8*>(heap->alloc(size, i & 1 ? -int(alignment) : int(alignment)));
        require(memory, "mixed head/tail allocation");
        const auto address = reinterpret_cast<std::uintptr_t>(memory);
        require(address % std::max<unsigned>(alignment, alignof(void*)) == 0, "native alignment");
        require(address >= reinterpret_cast<std::uintptr_t>(heap->mStart) &&
                address <= reinterpret_cast<std::uintptr_t>(heap->mEnd) &&
                size <= reinterpret_cast<std::uintptr_t>(heap->mEnd) - address, "allocation remains in backing extent");
        for (unsigned n = 0; n < count; ++n) {
            const auto other = reinterpret_cast<std::uintptr_t>(live[n].data);
            require(address + size <= other || other + live[n].size <= address, "live allocations do not overlap");
        }
        const auto value = u8(i + 1);
        std::memset(memory, value, size);
        live[count++] = {memory, size, value};
        require(heap->check(), "heap partition invariant");
    }
    for (const auto& allocation : live) {
        require(std::all_of(allocation.data, allocation.data + allocation.size,
                           [&](u8 value) { return value == allocation.value; }), "later allocations preserve earlier bytes");
        const auto remaining = heap->getTotalFreeSize();
        heap->free(allocation.data);
        require(heap->getTotalFreeSize() == remaining, "individual free preserves original solid policy");
    }
    const auto free = heap->getTotalFreeSize();
    for (int alignment : {INT_MIN, 3, -3}) require(!heap->alloc(32, alignment), "invalid alignment rejected");
    for (u32 size : {u32(INT_MAX), UINT32_MAX}) require(!heap->alloc(size, 16), "oversized allocation rejected");
    require(!heap->alloc(heap->mSize, 16), "exhaustion rejected");
    require(heap->getTotalFreeSize() == free && heap->check(), "failed allocation does not move cursors");
    heap->freeAll();
    require(heap->getTotalFreeSize() == initial && heap->check(), "freeAll restores complete payload");
    require(heap->alloc(0, 0), "zero allocation has native minimum size");
    heap->freeAll();
}
void disposal(JKRSolidHeap* heap) {
    const auto free = heap->getTotalFreeSize();
    auto* head = new (heap, 16) Node;
    auto* tail = new (heap, -16) Node;
    require(head && tail && Node::alive == 2, "registered head/tail disposers");
    const auto head_end = heap->mSolidHead;
    heap->freeTail();
    require(Node::alive == 1 && heap->mSolidHead == head_end && heap->mSolidTail == heap->mEnd,
            "tail rewind disposes only tail objects");
    auto* child = JKRExpHeap::create(4096, heap, false);
    require(child && child->getParent() == heap, "nested expandable heap in solid storage");
    auto* nested = new (child, 16) Node;
    require(nested && Node::alive == 2, "nested disposer");
    heap->freeAll();
    require(Node::alive == 0 && heap->mChildTree.getNumChildren() == 0 && heap->check() &&
                heap->getTotalFreeSize() == free, "freeAll destroys child users before reclaiming backing");
}
void new_and_errors(JKRSolidHeap* heap) {
    const auto free = heap->getTotalFreeSize();
    {
        galaxy::compat::HeapAllocationScope scope(heap);
        auto* value = new std::array<u8, 73>;
        require(JKRHeap::findFromRoot(value) == heap, "ordinary scoped new selects solid heap");
        value->fill(17);
        delete value;
        require(heap->getTotalFreeSize() < free, "ordinary delete retains bump storage until group release");
    }
    heap->freeAll();
    const auto previous = JKRHeap::mErrorHandler;
    JKRHeap::mErrorHandler = returning_error; heap->mErrorFlag = true;
    require(!heap->alloc(heap->mSize + 1, 16) && errors == 1, "raw failure invokes configured handler");
    {
        galaxy::compat::HeapAllocationScope scope(heap);
        require(!::operator new(heap->mSize + 1, std::nothrow), "standard nothrow preserves allocation failure");
        require(errors == 1, "standard allocation suppresses legacy fatal callback");
    }
    heap->mErrorFlag = false; JKRHeap::mErrorHandler = previous;
    require(heap->check() && heap->getTotalFreeSize() == free, "failure leaves heap intact");
}
}
int main() {
    void* storage = nullptr;
    require(posix_memalign(&storage, 64, 256 * 1024) == 0, "root arena");
    require(galaxy::compat::configure_heap_arena(storage, 256 * 1024), "arena configuration");
    auto* root = JKRExpHeap::createRoot(1, false);
    require(root, "root heap");
    const auto free = root->getTotalFreeSize();
    require(!JKRSolidHeap::create(32, root, false) && !JKRSolidHeap::create(u32(INT_MAX), root, false), "invalid or excessive heap creation");
    auto* heap = JKRSolidHeap::create(65536, root, false);
    require(heap && heap->getHeapType() == 'SLID', "solid heap creation");
    allocations(heap); disposal(heap); new_and_errors(heap);
    require(heap->resize(heap->mStart, 4) == -1, "individual resize unsupported");
    heap->destroy();
    require(root->check() && root->getTotalFreeSize() == free, "heap destruction recovers exact parent allocation");
    auto* largest = JKRSolidHeap::create(UINT32_MAX, root, false);
    require(largest && largest->check(), "largest available parent allocation");
    largest->destroy();
    require(root->getTotalFreeSize() == free && root->check(), "largest heap returns backing");
    root->destroy(); std::free(storage);
    std::puts("Native solid heap allocation, rewind and nested ownership tests passed");
}
