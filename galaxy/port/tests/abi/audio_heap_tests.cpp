#include <JSystem/JAudio2/JAUStreamDataMgr.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>

namespace {
void require(bool ok, const char* reason) {
    if (!ok) { std::fprintf(stderr, "audio heap: %s\n", reason); std::abort(); }
}
void native_heap() {
    alignas(32) std::array<u8, 4096> bytes;
    require(reinterpret_cast<uintptr_t>(bytes.data()) > UINT32_MAX, "high native allocation fixture");
    JASHeap root, first, second, tail, filler, reused;
    root.initRootHeap(bytes.data() + 1, bytes.size() - 1);
    require(root.getBase() == bytes.data() + 32 && root.getSize() == bytes.size() - 32, "full-width aligned root bounds");
    require(first.alloc(&root, 256) && second.alloc(&root, 256), "head allocation");
    require(first.getBase() == bytes.data() + 32 && second.getBase() == bytes.data() + 288, "native child addresses");
    require(tail.allocTail(&root, 256), "tail allocation");
    require(tail.getBase() == bytes.data() + bytes.size() - 256, "tail address");
    require(filler.alloc(&root, 3296), "fill head-to-tail gap");
    require(first.free() && reused.alloc(&root, 256), "reuse an interior gap when the append area is full");
    require(reused.getBase() == bytes.data() + 32, "best-fit gap retains full-width address");
    require(reused.getBase() >= root.mBase && reused.mBase + reused.mSize <= tail.mBase, "allocation stays before tail");
    require(root.free(), "recursive child release");
    require(!second.isAllocated() && !tail.isAllocated() && !filler.isAllocated() && !reused.isAllocated(), "children released");
}
void aram_heap() {
    JASHeap root;
    root.initRootHeap(reinterpret_cast<void*>(uintptr_t{0x4000}), 8192);
    {
        JAUStreamStaticAramMgr manager;
        manager.alloc(&root, u32{1024});
        u32 bytes = 0;
        auto* first = manager.newStreamAram(&bytes);
        require(reinterpret_cast<uintptr_t>(first) == 0x4000 && bytes == 1024, "first ARAM offset");
        require(reinterpret_cast<uintptr_t>(manager.newStreamAram(&bytes)) == 0x4400, "second ARAM offset");
        require(!manager.newStreamAram(&bytes), "ARAM slots exhausted");
        require(manager.deleteStreamAram(0x4000) && !manager.deleteStreamAram(0x4000), "ARAM release identity");
        require(manager.newStreamAram(&bytes) == first, "released slot reused");
    }
    require(root.getCurOffset() == 0 && !root.getFirstChild(), "manager destruction releases ARAM children");
    {
        JAUStreamStaticAramMgr manager;
        manager.mHeaps[0].mBase = reinterpret_cast<u8*>((uintptr_t{1} << 40) | 0x4000);
        manager.mHeaps[0].mSize = 32;
        manager.mSize = 1;
        u32 bytes;
        manager.newStreamAram(&bytes);
        require(!manager.deleteStreamAram(0x4000), "high native address cannot alias a 32-bit ARAM offset");
        manager.mHeaps[0].mBase = nullptr;
    }
    root.free();
}
}
int main() {
    native_heap(); aram_heap();
    std::puts("native JAS heap and ARAM stream identity passed; no DSP/audio playback");
}
