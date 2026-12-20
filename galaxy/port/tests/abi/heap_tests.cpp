#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {
void require(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "heap check failed: %s\n", message); std::abort(); }
}
std::uintptr_t address(const void* p) { return reinterpret_cast<std::uintptr_t>(p); }
struct Arena {
    void* storage{};
    JKRExpHeap* root{};
    explicit Arena(std::size_t size = 1 << 20) {
        require(posix_memalign(&storage, 64, size) == 0, "backing allocation");
        require(address(storage) > UINT32_MAX, "real address above 4 GiB");
        require(galaxy::compat::configure_heap_arena(storage, size), "register caller-owned arena");
        root = JKRExpHeap::createRoot(1, false);
        require(root && root->check(), "root construction");
    }
    ~Arena() { if (root) root->destroy(); std::free(storage); }
};
struct Allocation { void* pointer{}; u32 size{}; unsigned char pattern{}; };
void verify(const Allocation& block) {
    if (!block.pointer) return;
    auto* bytes = static_cast<unsigned char*>(block.pointer);
    for (u32 i = 0; i < block.size; ++i) require(bytes[i] == block.pattern, "live payload preserved");
}
void validate_structure(JKRExpHeap* heap) {
    require(heap->check(), "original heap invariant check");
    struct Range { std::uintptr_t begin, end; };
    std::vector<Range> ranges;
    auto add = [&](JKRExpHeap::CMemBlock* block, bool used) {
        for (unsigned count = 0; block; block = block->mNext) {
            require(++count < 100000, "list has no cycle");
            require(address(block) % alignof(JKRExpHeap::CMemBlock) == 0, "native header alignment");
            ranges.push_back({address(block) - (used ? block->getAlignment() : 0), address(block->getContent()) + block->mSize});
        }
    };
    add(heap->mHeadFreeList, false); add(heap->mHeadUsedList, true);
    std::sort(ranges.begin(), ranges.end(), [](Range a, Range b) { return a.begin < b.begin; });
    std::uintptr_t next = address(heap->mStart);
    for (auto range : ranges) { require(range.begin == next && range.end >= range.begin, "complete non-overlapping arena partition"); next = range.end; }
    require(next == address(heap->mEnd), "partition covers exact arena");
}
void randomized() {
    Arena arena;
    auto* heap = arena.root;
    const auto initial_free = heap->getTotalFreeSize();
    std::array<Allocation, 160> slots{};
    std::uint32_t state = 0x7613d92b;
    auto random = [&]() { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; };
    for (unsigned step = 0; step < 50000; ++step) {
        auto& block = slots[random() % slots.size()];
        if (!block.pointer) {
            const u32 size = random() % 3072 + 1;
            const int alignment = (1 << (random() % 11)) * ((random() & 1) ? -1 : 1);
            void* pointer = heap->alloc(size, alignment);
            if (pointer) {
                require(address(pointer) % std::max(8, std::abs(alignment)) == 0, "head/tail alignment");
                block = {pointer, size, static_cast<unsigned char>(random())};
                std::memset(pointer, block.pattern, size);
            }
        } else if (random() % 3) {
            verify(block);
            heap->free(block.pointer);
            block = {};
        } else {
            verify(block);
            const u32 size = random() % 4096 + 1;
            const s32 actual = heap->resize(block.pointer, size);
            if (actual >= 0) {
                require(static_cast<u32>(actual) >= size, "resize capacity");
                block.size = std::min(block.size, size); verify(block);
                block.size = size; std::memset(block.pointer, block.pattern, size);
            } else verify(block);
        }
        if (step % 97 == 0) { validate_structure(heap); for (auto block : slots) verify(block); }
    }
    for (auto block : slots) if (block.pointer) { verify(block); heap->free(block.pointer); }
    validate_structure(heap);
    require(heap->isEmpty() && heap->getTotalFreeSize() == initial_free, "complete coalescence after randomized workload");
}
void boundaries() {
    Arena arena(1 << 16);
    auto* heap = arena.root;
    require(heap->mStart >= static_cast<u8*>(arena.storage) + sizeof(JKRExpHeap), "root reserves actual native heap object");
    require(!JKRExpHeap::createRoot(1, false), "duplicate root rejected");
    require(!heap->alloc(UINT32_MAX, 16) && !heap->alloc(1, INT_MIN), "overflow and INT_MIN alignment rejected");
    require(!heap->alloc(8, 3) && !heap->alloc(8, -6), "non-power-of-two alignment rejected");
    require(!JKRExpHeap::create(16, heap, false), "undersized child rejected");
    unsigned char copy_bytes[]{0,1,2,3,4,5,6,7};
    JKRHeap::copyMemory(copy_bytes+1,copy_bytes,3);
    require(copy_bytes[0]==0 && copy_bytes[1]==0 && copy_bytes[2]==1 && copy_bytes[3]==2 && copy_bytes[4]==4,"exact-byte overlapping copy and sentinel");
    char outside;
    heap->free(nullptr); heap->free(&outside); heap->free(heap->mEnd);
    require(heap->do_getSize(&outside) == -1 && heap->resize(&outside, 32) == -1, "foreign pointers rejected before header read");
    void* zero = heap->alloc(0, 0);
    require(zero && heap->do_getSize(zero) >= 8, "zero allocation gets one quantum");
    require(heap->resize(zero, UINT32_MAX) == -1, "resize overflow rejected");
    heap->free(zero);
    const auto initial = heap->getTotalFreeSize();
    std::vector<void*> allocations;
    while (auto* p = heap->alloc(8, 0)) allocations.push_back(p);
    require(!allocations.empty(), "exhaustion workload allocated storage");
    validate_structure(heap);
    for (std::size_t i = 0; i < allocations.size(); i += 2) heap->free(allocations[i]);
    for (std::size_t i = 1; i < allocations.size(); i += 2) heap->free(allocations[i]);
    require(heap->getTotalFreeSize() == initial, "exhaustion recovers all memory");
    require(heap->do_changeGroupID(7) == 0xff && heap->do_getCurrentGroupId() == 7,"group selection");
    void* grouped=heap->alloc(24,16); require(grouped && heap->getUsedSize(7)>=24,"group accounting");
    JKRHeap::TState before{}, after{}; heap->state_register(&before,7); heap->free(grouped); heap->state_register(&after,7);
    require(!heap->state_compare(before,after) && heap->getUsedSize(7)==0,"native address checksum and released group");
    heap->do_changeGroupID(0xff);
    const u32 maximum = heap->getMaxAllocatableSize(32);
    void* whole = heap->alloc(maximum, 32);
    require(whole && maximum > 0, "max allocatable size is realizable");
    heap->free(whole); validate_structure(heap);
    void* a = heap->alloc(64, 8), *b = heap->alloc(64, 8), *c = heap->alloc(64, 8);
    require(heap->resize(a, 256) == -1, "live neighbor blocks growth");
    heap->free(b);
    require(heap->resize(a, 120) >= 120, "growth consumes adjacent free block");
    require(heap->resize(a, 8) >= 8, "shrink produces aligned free block");
    heap->free(a); heap->free(c); validate_structure(heap);
    require(heap->getTotalFreeSize() == initial, "resize recovers exact arena");
}
struct Disposer : JKRDisposer {
    int* destroyed;
    bool recursive;
    Disposer(int* count, bool recurse = false) : destroyed(count), recursive(recurse) {}
    ~Disposer() override {
        ++*destroyed;
        if (recursive) { void* p = mHeap->alloc(16, 8); require(p, "recursive allocation in disposer"); mHeap->free(p); }
    }
};
// Owns a child heap created after itself, as MoviePlayerSimple does.
struct HeapOwner : JKRDisposer {
    JKRExpHeap* heap;
    explicit HeapOwner(JKRHeap* parent) : heap(JKRExpHeap::create(4096, parent, false)) {}
    ~HeapOwner() override { JKRHeap::destroy(heap); }
};
void nested_and_disposers() {
    Arena arena;
    auto* root = arena.root;
    const auto initial = root->getTotalFreeSize();
    auto* child = JKRExpHeap::create(65536, root, false);
    auto* grandchild = JKRExpHeap::create(16384, child, false);
    require(child && grandchild && child->getParent() == root && grandchild->getParent() == child, "native child tree");
    int destroyed = 0;
    auto* d = new (grandchild, 0) Disposer(&destroyed);
    require(d && JKRHeap::findFromRoot(d) == grandchild && d->mHeap == grandchild, "innermost heap owns disposer");
    grandchild->becomeCurrentHeap();
    child->destroy();
    require(destroyed == 1 && root->mChildTree.getNumChildren() == 0, "nested disposal removes every child");
    require(JKRHeap::getCurrentHeap() == root, "current heap restored to live parent");
    require(root->getTotalFreeSize() == initial, "nested backing blocks returned");
    auto* owning = JKRExpHeap::create(65536, root, false);
    auto* owner = new (owning, 0) HeapOwner(owning);
    require(owner && owner->heap && owner->heap->getParent() == owning, "owner creates its child heap");
    owning->destroy();
    require(root->mChildTree.getNumChildren() == 0 && root->getTotalFreeSize() == initial,
            "disposers run in creation order, so an owner destroys its own child heap");
    int head_count = 0, tail_count = 0;
    auto* head = new (root, 8) Disposer(&head_count, true);
    auto* tail = new (root, -32) Disposer(&tail_count, true);
    require(head && tail, "head/tail disposer construction");
    root->freeTail();
    require(tail_count == 1 && head_count == 0, "freeTail disposes tail allocations only");
    root->dispose(head, sizeof(*head));
    require(head_count == 1, "native-width targeted disposer range");
    root->free(head);
    void* external = nullptr; require(posix_memalign(&external, 32, 8192) == 0, "external child storage");
    auto* external_child = JKRExpHeap::create(external, 8192, root, false);
    require(external_child, "external child construction");
    auto* external_disposer = new (external_child, 0) Disposer(&destroyed);
    require(external_disposer && JKRHeap::findFromRoot(external_disposer) == external_child, "external arena ownership lookup");
    root->freeAll();
    require(destroyed == 2 && root->mChildTree.getNumChildren() == 0, "freeAll disposes external children");
    std::free(external);
    validate_structure(root);
    auto* sized_child = JKRExpHeap::create(65536, root, false);
    void* live = sized_child->alloc(128, 16);
    std::memset(live, 0x73, 128);
    require(sized_child->adjustSize() > 0, "child adjusts parent reservation");
    verify({live,128,0x73}); validate_structure(sized_child); validate_structure(root);
    sized_child->destroy();
    require(root->getTotalFreeSize() == initial, "adjusted child backing coalesces");
}
void concurrency() {
    Arena arena;
    auto* root = arena.root;
    std::atomic<bool> ready{false}, attempt{false};
    OSMutex mutex;
    OSInitMutex(&mutex); OSLockMutex(&mutex); OSLockMutex(&mutex);
    std::thread contender([&] {
        require(JKRHeap::getCurrentHeap() == nullptr, "new threads have no inherited current heap");
        require(!OSTryLockMutex(&mutex), "trylock fails while another thread owns recursive mutex");
        ready = true;
        OSLockMutex(&mutex); attempt = true; OSUnlockMutex(&mutex);
    });
    while (!ready.load()) std::this_thread::yield();
    OSUnlockMutex(&mutex);
    require(!attempt.load(), "one recursive unlock does not release ownership");
    OSUnlockMutex(&mutex); contender.join();
    require(attempt.load(), "final recursive unlock releases waiter");
    require(OSTryLockMutex(&mutex) && OSTryLockMutex(&mutex), "trylock recursively reacquires on owner thread");
    OSUnlockMutex(&mutex); OSUnlockMutex(&mutex);
    OSDestroyMutex(&mutex);
    const auto initial = root->getTotalFreeSize();
    std::array<std::thread, 4> threads;
    for (auto& thread : threads) thread = std::thread([&] {
        root->becomeCurrentHeap();
        for (unsigned i = 0; i < 4000; ++i) {
            void* p = JKRHeap::alloc(64 + i % 128, (i & 1) ? -64 : 32, nullptr);
            require(p, "concurrent allocation");
            std::memset(p, 0xb3, 64 + i % 128);
            JKRHeap::free(p, nullptr);
        }
    });
    for (auto& thread : threads) thread.join();
    require(JKRHeap::getCurrentHeap() == root, "thread current heaps remain independent");
    require(root->getTotalFreeSize() == initial, "concurrent workload recovers storage");
    validate_structure(root);
}
}
int main() {
    require(!JKRExpHeap::createRoot(1, false), "root requires explicit bootstrap arena");
    require(!galaxy::compat::configure_heap_arena(nullptr, 65536), "null arena rejected");
    boundaries(); randomized(); nested_and_disposers(); concurrency();
    require(JKRHeap::sRootHeap == nullptr && JKRHeap::sSystemHeap == nullptr && JKRHeap::sCurrentHeap == nullptr, "root teardown clears ownership");
    std::puts("heap allocator, lifetime, alignment, randomized and recursive-mutex tests passed");
}
