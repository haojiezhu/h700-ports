#include <Game/System/BinaryDataChunkHolder.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static_assert(offsetof(BinaryDataChunkHolderChunkData, mData) == 12);
namespace {
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "save chunk: %s\n", reason); std::abort(); }
}
struct Chunk : BinaryDataChunkBase {
    std::array<u8, 8> value{{0x91, 2, 3, 4, 5, 6, 7, 0xfe}};
    unsigned reads = 0;
    u32 makeHeaderHashCode() const override { return 0x10203040; }
    u32 getSignature() const override { return 0x50524f42; }
    s32 serialize(u8* output, u32 capacity) const override {
        require(capacity >= value.size(), "payload capacity");
        std::memcpy(output, value.data(), value.size()); return value.size();
    }
    s32 deserialize(const u8* input, u32 size) override {
        require(size == value.size(), "fixed-format payload length");
        require(!std::memcmp(input, value.data(), size), "fixed-format payload bytes");
        ++reads; return 0;
    }
    void initializeData() override {}
};
struct Holder : BinaryDataChunkHolder {
    Holder() : BinaryDataChunkHolder(64, 1) {}
    ~Holder() { delete[] static_cast<u8*>(mData); delete[] mChunks; }
};
}
int main() {
    Chunk chunk; Holder holder; holder.addChunk(&chunk);
    alignas(8) std::array<u8, 64> fixed{};
    fixed[0] = 1; fixed[1] = 1;
    const std::array<u32, 3> header{{chunk.getSignature(), chunk.makeHeaderHashCode(), 20}};
    std::memcpy(fixed.data() + 4, header.data(), 12);
    std::memcpy(fixed.data() + 16, chunk.value.data(), chunk.value.size());
    require(BinaryDataChunkHolder::calcBinarySize(fixed.data()) == 24, "fixed chunk extent");
    require(holder.loadFromFileBinary(fixed.data(), 24) && chunk.reads == 1,
            "read payload at the original twelve-byte offset");
    std::array<u8, 64> output; output.fill(0xa7);
    require(holder.makeFileBinary(output.data(), output.size()) == 24, "serialized extent");
    require(!std::memcmp(output.data(), fixed.data(), 24), "write fixed-format chunk bytes");
    for (unsigned i = 24; i < output.size(); ++i) require(output[i] == 0xa7, "write tail preserved");
    require(holder.loadFromFileBinary(output.data(), 24) && chunk.reads == 2, "save-load round trip");
    std::puts("Save chunks: original payload offset, fixed bytes and round trip passed");
}
