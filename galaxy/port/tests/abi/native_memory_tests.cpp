#include "compat/native_heap.hpp"
#include <Game/Util/MemoryUtil.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
void require(bool condition, const char* reason) {
    if (!condition) { std::fprintf(stderr, "Memory utility check failed: %s\n", reason); std::abort(); }
}
void byte_operations() {
    std::array<u8, 288> source{}, destination{}, expected{};
    for (unsigned i = 0; i < source.size(); ++i) source[i] = u8(i * 73 + 19);
    for (unsigned size = 0; size <= 256; ++size) {
        for (unsigned from = 0; from < 16; ++from) for (unsigned to = 0; to < 16; ++to) {
            destination.fill(0xc7); expected.fill(0xc7);
            std::copy_n(source.data() + from, size, expected.data() + to);
            MR::copyMemory(destination.data() + to, source.data() + from, size);
            require(destination == expected, "copy preserves all alignment combinations and surrounding bytes");
        }
        for (unsigned to = 0; to < 32; ++to) for (u8 value : {u8(0), u8(0xff), u8(0x83)}) {
            destination = expected = source;
            std::fill_n(expected.data() + to, size, value);
            MR::fillMemory(destination.data() + to, value, size);
            require(destination == expected, "fill/zero preserve surrounding bytes");
        }
    }
    for (unsigned from = 0; from < 16; ++from) for (unsigned to = 0; to < 16; ++to) {
        destination = expected = source;
        std::copy_n(source.data() + from, 256, expected.data() + to);
        MR::copyMemory(destination.data() + to, destination.data() + from, 256);
        require(destination == expected, "in-place tag replacement handles both overlap directions");
    }
    MR::copyMemory(nullptr, nullptr, 0); MR::zeroMemory(nullptr, 0); MR::fillMemory(nullptr, 127, 0);
}
void checksums() {
    const u8 bytes[] = {0x12,0x34,0xab,0xcd,0xff,0xff,0x80,0x00,0x53};
    require(MR::calcCheckSum(bytes, 0) == 0, "empty checksum");
    require(MR::calcCheckSum(bytes, 2) == 0x1234edcb, "serialized big-endian halfword");
    require(MR::calcCheckSum(bytes, 4) == 0xbe0141fd, "paired sum and complement");
    require(MR::calcCheckSum(bytes, 8) == 0x3e00c1fc, "16-bit wrap and signed high bit");
    require(MR::calcCheckSum(bytes, 9) == MR::calcCheckSum(bytes, 8), "trailing odd byte ignored like original");
    std::array<u8, 10> unaligned{};
    std::copy(std::begin(bytes), std::end(bytes), unaligned.begin()+1);
    require(MR::calcCheckSum(unaligned.data()+1, 9) == 0x3e00c1fc, "unaligned original bytes");
    require(MR::calcCheckSum(nullptr, 0) == 0, "empty null checksum");
}
void allocator_pair() {
    void* storage = nullptr;
    require(posix_memalign(&storage, 64, 65536) == 0, "heap backing");
    require(galaxy::compat::configure_heap_arena(storage, 65536), "heap configuration");
    auto* heap = JKRExpHeap::createRoot(1, false);
    require(heap, "native heap");
    const auto free = heap->getTotalFreeSize();
    {
        galaxy::compat::HeapAllocationScope scope(heap);
        auto& allocator = MR::NewDeleteAllocator::sAllocator;
        auto* data = static_cast<u8*>(allocator.pFunc->pfAlloc(&allocator, 327));
        require(data && JKRHeap::findFromRoot(data) == heap, "MEM allocator uses active game heap");
        MR::fillMemory(data, 0xa9, 327);
        allocator.pFunc->pfFree(&allocator, data);
    }
    require(heap->check() && heap->getTotalFreeSize() == free, "paired array deletion recovers allocation");
    heap->destroy(); std::free(storage);
}
}
int main() {
    byte_operations(); checksums(); allocator_pair();
    std::puts("Native memory utilities and serialized checksum tests passed");
}
