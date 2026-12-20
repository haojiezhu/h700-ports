#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JASHeapCtrl.hpp>
#include <JSystem/JAudio2/JASChannel.hpp>
#include <JSystem/JAudio2/JAIStream.hpp>
#include <JSystem/JAudio2/JAISoundChild.hpp>
#include <Game/AudioLib/AudSeStrategy.hpp>
#include <Game/RhythmLib/AudMePlayer.hpp>
#include <Game/Speaker/SpkSound.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace {
void require(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "audio pool check failed: %s\n", message); std::abort(); }
}
std::uintptr_t address(const void* pointer) { return reinterpret_cast<std::uintptr_t>(pointer); }
struct Arena {
    void* storage = nullptr;
    JKRExpHeap* root;
    Arena() {
        require(posix_memalign(&storage, 64, 1 << 20) == 0, "arena storage");
        require(galaxy::compat::configure_heap_arena(storage, 1 << 20), "arena configuration");
        root = JKRExpHeap::createRoot(1, false);
        require(root, "native root");
        JASKernel::sSystemHeap = root;
    }
    ~Arena() {
        JASKernel::sSystemHeap = nullptr;
        root->destroy();
        std::free(storage);
    }
};

void fixed_pool(JKRExpHeap* root) {
    const auto initial = root->getTotalFreeSize();
    {
        JASMemPool<char> pool;
        pool.newMemPool(3);
        require(pool.getTotalMemCount() == 3 && pool.getFreeMemCount() == 3, "tiny slots initialized");
        void* a = pool.alloc(1), *b = pool.alloc(1), *c = pool.alloc(1);
        require(a && b && c && a != b && b != c && a != c, "distinct tiny slots");
        require(address(a) % alignof(std::max_align_t) == 0, "native slot alignment");
        *static_cast<char*>(a) = 7; *static_cast<char*>(b) = 11; *static_cast<char*>(c) = 19;
        require(!pool.alloc(1) && pool.getUsedMemCount() == 3, "exhaustion and high-water count");
        pool.free(b, 1);
        require(pool.alloc(1) == b, "LIFO reuse");
        pool.newMemPool(2);
        require(pool.getTotalMemCount() == 5 && pool.getFreeMemCount() == 2, "growth while slots live");
        require(*static_cast<char*>(a) == 7 && *static_cast<char*>(c) == 19, "pointer-sized links do not overwrite live neighbors");
        require(!pool.alloc(SIZE_MAX) && !pool.alloc(2), "native-width oversized requests rejected");
        require(!pool.alloc(1, 3) && !pool.alloc(1, 128), "invalid or excessive alignment rejected");
        pool.free(nullptr, 1); pool.newMemPool(-1); pool.newMemPool(0);
        require(pool.getTotalMemCount() == 5 && pool.getFreeMemCount() == 2, "null free and nonpositive growth unchanged");
        pool.free(a, 1); pool.free(b, 1); pool.free(c, 1);
        require(pool.getUsedMemCount() == 3 && pool.getFreeMemCount() == 5, "high-water retained after complete return");
    }
    require(root->getTotalFreeSize() == initial && root->check(), "pool destruction returns backing storage");
    {
        JASGenericMemPool pool;
        pool.newMemPool(SIZE_MAX, 2);
        pool.newMemPool(16, 2, SIZE_MAX);
        pool.newMemPool(16, 2, 0);
        require(pool.getTotalMemCount() == 0, "size/alignment overflow rejected before allocation");
        pool.newMemPool(16, 2);
        pool.newMemPool(32, 2);
        pool.newMemPool(16, 2, 128);
        require(pool.getTotalMemCount() == 2, "one fixed size and alignment per pool");
        pool.mTotalMemCount = UINT32_MAX - 1;
        pool.newMemPool(16, 2);
        require(pool.mTotalMemCount == UINT32_MAX - 1, "count overflow rejected");
        pool.mTotalMemCount = 2;
    }
    {
        JASMemPool<std::array<char, 4096>> pool;
        pool.newMemPool(INT_MAX);
        const auto count = pool.getTotalMemCount();
        require(count > 0 && count < 256 && pool.getFreeMemCount() == count, "partial OOM counts only initialized slots");
    }
    require(root->getTotalFreeSize() == initial && root->check(), "partial growth destruction recovers capacity");
}

struct Tiny : JASPoolAllocObject<Tiny> {
    static unsigned constructed, destroyed;
    char value = 7;
    Tiny() { ++constructed; }
    ~Tiny() { ++destroyed; }
};
unsigned Tiny::constructed, Tiny::destroyed;
struct Larger : Tiny { char padding[64]; };
struct Padded : JASPoolAllocObject<Padded> { char bytes[128]; };
struct alignas(128) MoreAligned : Padded {};
static_assert(sizeof(MoreAligned) == sizeof(Padded));
struct alignas(128) Aligned : JASPoolAllocObject<Aligned> { char bytes[128]{}; };
struct Throwing : JASPoolAllocObject<Throwing> { Throwing() { throw 37; } };
struct alignas(128) AlignedThrowing : JASPoolAllocObject<AlignedThrowing> { AlignedThrowing() { throw 47; } };
struct Multi : JASPoolAllocObject_MultiThreaded<Multi> { unsigned value = 31; };

template <class T> void reset_static_pool() {
    using Pool = std::remove_reference_t<decltype(T::memPool_)>;
    T::memPool_.~Pool();
    ::new (static_cast<void*>(&T::memPool_)) Pool;
}
void class_allocation(JKRExpHeap* root) {
    const auto initial = root->getTotalFreeSize();
    Tiny::newMemPool(2);
    auto* a = new Tiny; auto* b = new Tiny;
    require(a && b && Tiny::constructed == 2, "class construction");
    require(!(new Tiny) && Tiny::constructed == 2, "nullable new skips constructor on exhaustion");
    delete a;
    auto* reused = new Tiny;
    require(reused == a && reused->value == 7 && Tiny::constructed == 3, "new lifetime at reused slot");
    delete b; delete reused;
    require(Tiny::destroyed == 3 && Tiny::memPool_.getFreeMemCount() == 2, "sized delete returns slots after destruction");
    require(!(new Larger) && Tiny::constructed == 3, "oversized derived class cannot overrun base pool");
    require(!Tiny::operator new(SIZE_MAX), "class new rejects size_t overflow");
    Padded::newMemPool(1);
    require(!(new MoreAligned) && Padded::memPool_.getFreeMemCount() == 1, "same-size over-aligned derived class rejected");
    Aligned::newMemPool(2);
    auto* aligned = new Aligned;
    require(aligned && address(aligned) % 128 == 0, "over-aligned class allocation");
    aligned->bytes[127] = 97;
    delete aligned;
    require(Aligned::memPool_.getFreeMemCount() == 2, "aligned sized delete");
    Throwing::newMemPool(1); AlignedThrowing::newMemPool(1);
    try { (void)new Throwing; require(false, "constructor should throw"); } catch (int value) { require(value == 37, "constructor exception preserved"); }
    try { (void)new AlignedThrowing; require(false, "aligned constructor should throw"); } catch (int value) { require(value == 47, "aligned constructor exception preserved"); }
    require(Throwing::memPool_.getFreeMemCount() == 1 && AlignedThrowing::memPool_.getFreeMemCount() == 1, "throwing constructor invokes matching pool delete");
    Multi::newMemPool(1);
    auto* multi = new Multi;
    require(multi && multi->value == 31 && !new Multi, "multithread class nullable new");
    delete multi;
    require(Multi::memPool_.getFreeMemCount() == 1, "multithread class sized delete");
    reset_static_pool<Tiny>(); reset_static_pool<Padded>(); reset_static_pool<Aligned>();
    reset_static_pool<Throwing>(); reset_static_pool<AlignedThrowing>(); reset_static_pool<Multi>();
    require(root->getTotalFreeSize() == initial && root->check(), "class pools release all storage before heap teardown");
}

template <class T> void concrete_layout() {
    JASMemPool<T> pool;
    pool.newMemPool(2);
    auto* a = static_cast<unsigned char*>(pool.alloc(sizeof(T)));
    auto* b = static_cast<unsigned char*>(pool.alloc(sizeof(T)));
    require(a && b && address(a) % alignof(T) == 0, "actual Petari class native pool layout");
    std::memset(a, 0x71, sizeof(T)); std::memset(b, 0x93, sizeof(T));
    require(a[sizeof(T)-1] == 0x71 && b[sizeof(T)-1] == 0x93, "actual Petari full-size storage independent");
    pool.free(a, sizeof(T)); pool.free(b, sizeof(T));
}
void concrete_layouts() {
    concrete_layout<JASChannel>();
    concrete_layout<JAIStream>(); concrete_layout<JAISoundChild>();
    concrete_layout<AudSeStrategy>();
    concrete_layout<AudMe>(); concrete_layout<SpkSound>();
}

using Chunks = JASMemChunkPool<128, JASThreadingModel::ObjectLevelLockable>;
void chunks(JKRExpHeap* root) {
    const auto initial = root->getTotalFreeSize();
    {
        Chunks pool;
        require(pool.mChunk && !pool.mChunk->checkArea(pool.mChunk), "native header excluded from payload membership");
        require(!pool.mChunk->checkArea(pool.mChunk->mBuffer + 128), "payload end excluded");
        auto* a = static_cast<unsigned char*>(pool.alloc(1));
        auto* b = static_cast<unsigned char*>(pool.alloc(3));
        require(a && b && a != b && address(a) % alignof(std::max_align_t) == 0 && address(b) % alignof(std::max_align_t) == 0, "aligned bump slots after odd-sized allocations");
        *a = 7; std::memset(b, 91, 3);
        auto* old = pool.mChunk;
        void* large = pool.alloc(128);
        require(large && pool.mChunk != old && *a == 7 && b[2] == 91, "new chunk preserves live old payload");
        pool.free(a); pool.free(b);
        require(pool.mChunk->getNextChunk() == nullptr, "empty older chunk is reclaimed");
        pool.free(large);
        require(pool.createNewChunk() && pool.mChunk->mUsedSize == 0, "empty head is revived");
        auto* reused = pool.alloc(128);
        require(reused == large, "revived chunk reuses payload start");
        pool.free(reused);
        require(!pool.alloc(SIZE_MAX) && !pool.alloc(129), "chunk size overflow rejected");
        pool.createNewChunk();
        void* zero = pool.alloc(0); void* next = pool.alloc(0);
        require(zero && next && zero != next, "zero requests have distinct live slots");
        const auto live = pool.mChunk->mChunks;
        pool.free(nullptr); pool.free(pool.mChunk);
        require(pool.mChunk->mChunks == live, "null and header pointers do not change accounting");
        pool.free(zero); pool.free(next);
        typename JASThreadingModel::ObjectLevelLockable<Chunks>::Lock nested(pool);
        void* recursive = pool.alloc(16); require(recursive, "recursive lock permits nested pool API"); pool.free(recursive);
    }
    {
        JASMemChunkPool<128, JASThreadingModel::SingleThreaded> pool;
        void* data = pool.alloc(7); require(data, "selected single-thread policy instantiates"); pool.free(data);
    }
    require(root->getTotalFreeSize() == initial && root->check(), "chunk destruction recovers backing allocations");
    {
        std::vector<void*> exhausted;
        while (void* pointer = root->alloc(8, 16)) exhausted.push_back(pointer);
        Chunks pool;
        require(!pool.mChunk && !pool.alloc(16), "initial backing OOM is nullable");
        for (auto* pointer : exhausted) root->free(pointer);
        void* live = pool.alloc(128);
        require(live, "pool retries after initial backing OOM");
        exhausted.clear();
        while (void* pointer = root->alloc(8, 16)) exhausted.push_back(pointer);
        const auto* previous = pool.mChunk;
        require(!pool.alloc(16) && pool.mChunk == previous, "growth OOM retains existing chunk list");
        for (auto* pointer : exhausted) root->free(pointer);
        pool.free(live);
    }
    require(root->getTotalFreeSize() == initial && root->check(), "OOM retries recover exact heap capacity");
}

struct Payload { unsigned char bytes[64]; };
void concurrency(JKRExpHeap* root) {
    const auto initial = root->getTotalFreeSize();
    {
        JASMemPool_MultiThreaded<Payload> pool;
        pool.newMemPool(8);
        using Lock = JASThreadingModel::ObjectLevelLockable<decltype(pool)>::Lock;
        { Lock lock(pool); void* p = pool.alloc(sizeof(Payload)); require(p && pool.getFreeMemCount() == 7, "recursive fixed pool mutation and count reads"); pool.free(p, sizeof(Payload)); }
        std::mutex ownership;
        std::unordered_set<void*> live;
        std::array<std::thread, 4> workers;
        std::atomic<bool> start{false};
        for (unsigned index = 0; index < workers.size(); ++index) workers[index] = std::thread([&, index] {
            root->becomeCurrentHeap();
            while (!start.load()) std::this_thread::yield();
            for (unsigned i = 0; i < 5000; ++i) {
                if (i == 2500) pool.newMemPool(8);
                void* pointer = pool.alloc(sizeof(Payload));
                require(pointer, "concurrent fixed pool capacity");
                { std::lock_guard<std::mutex> lock(ownership); require(live.insert(pointer).second, "fixed slot never concurrently shared"); }
                std::memset(pointer, index + 1, sizeof(Payload));
                require(static_cast<unsigned char*>(pointer)[63] == index + 1, "concurrent payload retained");
                (void)pool.getFreeMemCount(); (void)pool.getUsedMemCount(); (void)pool.getTotalMemCount();
                { std::lock_guard<std::mutex> lock(ownership); require(live.erase(pointer) == 1, "fixed ownership released once"); }
                pool.free(pointer, sizeof(Payload));
            }
        });
        start = true;
        for (auto& worker : workers) worker.join();
        require(live.empty() && pool.getTotalMemCount() == 40 && pool.getFreeMemCount() == 40, "serialized growth/allocation/free accounting");
    }
    {
        Chunks pool;
        std::mutex ownership;
        std::unordered_set<void*> live;
        std::array<std::thread, 4> workers;
        for (unsigned index = 0; index < workers.size(); ++index) workers[index] = std::thread([&, index] {
            root->becomeCurrentHeap();
            for (unsigned i = 0; i < 3000; ++i) {
                const auto size = 1 + (i % 79);
                void* pointer = pool.alloc(size);
                require(pointer && address(pointer) % alignof(std::max_align_t) == 0, "concurrent aligned chunk allocation");
                { std::lock_guard<std::mutex> lock(ownership); require(live.insert(pointer).second, "chunk slots never concurrently shared"); }
                std::memset(pointer, index + 1, size);
                require(static_cast<unsigned char*>(pointer)[size - 1] == index + 1, "chunk payload retained");
                { std::lock_guard<std::mutex> lock(ownership); require(live.erase(pointer) == 1, "chunk ownership released once"); }
                pool.free(pointer);
            }
        });
        for (auto& worker : workers) worker.join();
        require(live.empty(), "concurrent chunk owners drained");
    }
    require(root->getTotalFreeSize() == initial && root->check(), "concurrent pools recover exact capacity after quiescence");
}
}
int main() {
    Arena arena;
    fixed_pool(arena.root); class_allocation(arena.root); concrete_layouts(); chunks(arena.root); concurrency(arena.root);
    std::puts("actual JAS pool allocation, lifetime, alignment, OOM, native class layout and concurrency tests passed");
}
