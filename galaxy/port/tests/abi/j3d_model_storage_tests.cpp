#include "compat/native_heap.hpp"
#include "compat/native_j3d_model.hpp"
#include <JSystem/J3DGraphBase/J3DStruct.hpp>
#include <JSystem/J3DGraphLoader/J3DModelLoader.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

using galaxy::assets::ByteView;
using namespace galaxy::compat;
#undef gx

namespace {
void require(bool v, const char *m) {
    if (!v)
        throw std::runtime_error(m);
}
void put16(std::vector<std::uint8_t> &b, std::size_t p, unsigned n) {
    b[p] = n >> 8;
    b[p + 1] = n;
}
void put32(std::vector<std::uint8_t> &b, std::size_t p, std::uint32_t n) {
    for (unsigned k = 0; k < 4; ++k)
        b[p + k] = n >> (24 - 8 * k);
}
std::vector<std::uint8_t> minimal() {
    std::vector<std::uint8_t> b(32 + 484 + 20);
    put32(b, 0, 0x4a334432);
    put32(b, 4, 0x626d7433);
    put32(b, 8, b.size());
    put32(b, 12, 2);
    const unsigned m = 32;
    put32(b, m, 0x4d415433);
    put32(b, m + 4, 484);
    put16(b, m + 8, 1);
    put32(b, m + 12, 132);
    put32(b, m + 16, 464);
    put32(b, m + 20, 468);
    put32(b, m + 88, 466);
    std::fill_n(b.begin() + m + 132, 332, 255);
    b[m + 132] = 1;
    b[m + 132 + 4] = 0;
    b[m + 466] = 1;
    put16(b, m + 468, 1);
    put16(b, m + 470, 65535);
    unsigned hash = 0;
    for (auto c : std::string("unit"))
        hash = hash * 3 + c;
    put16(b, m + 472, hash);
    put16(b, m + 474, 8);
    std::memcpy(b.data() + m + 476, "unit", 5);
    put32(b, m + 484, 0x54455831);
    put32(b, m + 488, 20);
    return b;
}
void texture_srt_assignment() {
    J3DTextureSRTInfo source{1.25f, -2.5f, -1234, 3.75f, -4.125f};
    J3DTextureSRTInfo target{0, 0, 0, 0, 0};
    target = source;
    require(target.mScaleX == source.mScaleX && target.mScaleY == source.mScaleY &&
                target.mRotation == source.mRotation && target.mTranslationX == source.mTranslationX &&
                target.mTranslationY == source.mTranslationY,
            "actual texture SRT assignment loses fields");
    target = target;
    require(target.mRotation == -1234 && target.mTranslationY == -4.125f, "texture SRT self assignment");
}
void synthetic() {
    auto b = minimal();
    auto r = native_model_resource({b.data(), b.size()});
    auto *block = reinterpret_cast<J3DMaterialBlock *>(static_cast<std::uint8_t *>(r->data()) + 32);
    require(block->mMaterialNum == 1 && block->mpMaterialInitData == 132 && block->mpNameTable == 468,
            "native material ABI");
    require(r->regions.empty(), "material-only fixture has no GPU sources");
    auto *index =
        reinterpret_cast<const std::uint16_t *>(static_cast<const std::uint8_t *>(r->data()) + 32 + 464);
    require(*index == 0, "native material remap");
    for (auto field : {0u, 4u, 8u, 12u, 32u, 36u, 44u, 48u, 52u, 120u}) {
        auto bad = b;
        put32(bad, field, 0xffffffffu);
        bool rejected = false;
        try {
            (void)native_model_resource({bad.data(), bad.size()});
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "malformed material header accepted");
    }
    for (auto field : {32u + 464, 32u + 474}) {
        auto bad = b;
        put16(bad, field, 65534);
        bool rejected = false;
        try {
            (void)native_model_resource({bad.data(), bad.size()});
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "out-of-range material/name index accepted");
    }
    for (unsigned delta : {0u, 4u}) {
        auto no_indirect = b;
        put32(no_indirect, 32 + 24, 468 + delta);
        (void)native_model_resource({no_indirect.data(), no_indirect.size()});
    }
    auto sentinel = b;
    put32(sentinel, 32 + 72, 482);
    put16(sentinel, 32 + 132 + 132, 0);
    put16(sentinel, 32 + 482, 0xffff);
    (void)native_model_resource({sentinel.data(), sentinel.size()});
    put16(sentinel, 32 + 482, 0);
    bool rejected_texture = false;
    try {
        (void)native_model_resource({sentinel.data(), sentinel.size()});
    } catch (const std::exception &) {
        rejected_texture = true;
    }
    require(rejected_texture, "material references absent texture");
    for (std::size_t n = 0; n < b.size(); ++n) {
        bool rejected = false;
        try {
            (void)native_model_resource({b.data(), n});
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "truncated material accepted");
    }
}
struct Sink : starlet::gx::CommandSink {
    bool draw(const starlet::gx::State &, const starlet::gx::Draw &, starlet::gx::MemoryReader &) override {
        return true;
    }
    bool bp_write(const starlet::gx::State &, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
void heap_disposal() {
    auto bytes = minimal();
    constexpr unsigned tex = 32 + 484;
    bytes.resize(tex + 96);
    put32(bytes, 8, bytes.size());
    put32(bytes, tex + 4, 96);
    put16(bytes, tex + 8, 1);
    put32(bytes, tex + 12, 32);
    bytes[tex + 32] = 1;
    put16(bytes, tex + 34, 8);
    put16(bytes, tex + 36, 4);
    bytes[tex + 52] = 1;
    bytes[tex + 53] = 1;
    bytes[tex + 56] = 1;
    put32(bytes, tex + 60, 32);
    alignas(64) static std::array<u8, 1024 * 1024> arena;
    require(configure_heap_arena(arena.data(), arena.size()), "model heap arena");
    auto *root = JKRExpHeap::createRoot(1, false);
    require(root, "model root heap");
    Sink sink;
    galaxy::gx::NativeGx context(sink);
    galaxy::gx::NativeGxBinding binding(context);
    auto before = root->getTotalFreeSize();
    for (unsigned pass = 0; pass < 3; ++pass) {
        {
            HeapAllocationScope game(root);
            auto resource = native_model_resource({bytes.data(), bytes.size()});
            require(resource->mHeap == root, "native model storage must be a game-heap disposer");
            require(!JKRHeap::findFromRoot(resource->data()),
                    "native model payload must not consume the fixed Wii scene heap");
            bind_native_model_sources(*resource);
            (void)new std::shared_ptr<NativeModelResource>(resource);
            require(context.source_count() == 1, "arena-owned model image source");
        }
        root->freeAll();
        require(context.source_count() == 0 && root->getTotalFreeSize() == before,
                "model heap disposal must release sources and owned metadata");
    }
    root->destroy();
    require(reset_heap_arena_configuration(), "model arena shutdown");
}
void corpus(const char *path) {
    std::ifstream f(path, std::ios::binary);
    require(bool(f), "missing original model");
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(f), {}};
    auto original = bytes;
    auto r = native_model_resource({bytes.data(), bytes.size()});
    auto *header = static_cast<J3DModelFileData *>(r->data());
    require(header->mMagic1 == 0x4a334432 && header->mBlockNum == 9, "native model header");
    auto *block = header->mBlocks;
    unsigned seen = 0;
    for (unsigned i = 0; i < header->mBlockNum; ++i) {
        require(block->mBlockSize >= 8, "native block size");
        if (block->mBlockType == 0x4a4e5431) {
            require(reinterpret_cast<J3DJointBlock *>(block)->mJointNum == 9, "original hand joint count");
            ++seen;
        }
        block =
            reinterpret_cast<J3DModelBlock *>(reinterpret_cast<std::uint8_t *>(block) + block->mBlockSize);
    }
    require(seen == 1 && reinterpret_cast<std::uint8_t *>(block) ==
                             reinterpret_cast<std::uint8_t *>(r->data()) + r->bytes,
            "native block walk");
    require(bytes == original, "model source mutated");
    for (auto region : r->regions)
        if (region.encoding == galaxy::gx::SourceEncoding::canonical_big_endian)
            require(!std::memcmp(static_cast<const std::uint8_t *>(r->data()) + region.offset,
                                 bytes.data() + region.offset, region.bytes),
                    "canonical GPU bytes changed");
    {
        Sink sink;
        galaxy::gx::NativeGx context(sink);
        galaxy::gx::NativeGxBinding binding(context);
        bind_native_model_sources(*r);
        require(context.source_count() == r->regions.size(), "model GPU sources registered once");
        for (std::size_t i = 0; i < r->regions.size(); ++i) {
            auto region = r->regions[i];
            std::vector<std::uint8_t> wire(region.bytes);
            require(context.copy(r->sources[i].token(), wire.data(), wire.size()),
                    "bound native model source read");
            require(!std::memcmp(wire.data(), bytes.data() + region.offset, wire.size()),
                    "GPU source roundtrip differs from original model");
        }
        r->sources.clear();
        require(context.source_count() == 0 && context.source_bytes() == 0, "model source leases release");
    }
    for (std::size_t n = 0; n < bytes.size(); n += 137) {
        bool rejected = false;
        try {
            (void)native_model_resource({bytes.data(), n});
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected, "truncated model accepted");
    }
    std::size_t envelope = 32;
    while (ByteView(bytes.data(), bytes.size()).be32(envelope) != 0x45565031)
        envelope += ByteView(bytes.data(), bytes.size()).be32(envelope + 4);
    auto old_size = ByteView(bytes.data(), bytes.size()).be32(envelope + 4);
    std::vector<std::uint8_t> packed(480);
    put32(packed, 0, 0x45565031);
    put32(packed, 4, packed.size());
    put16(packed, 8, 1);
    put32(packed, 12, 28);
    put32(packed, 16, 29);
    put32(packed, 20, 36);
    put32(packed, 24, 44);
    packed[28] = 2;
    put16(packed, 29, 2);
    put16(packed, 31, 3);
    put32(packed, 36, 0x3f000000);
    put32(packed, 40, 0x3f000000);
    auto repacked = bytes;
    repacked.erase(repacked.begin() + envelope, repacked.begin() + envelope + old_size);
    repacked.insert(repacked.begin() + envelope, packed.begin(), packed.end());
    put32(repacked, 8, repacked.size());
    auto aligned = native_model_resource({repacked.data(), repacked.size()});
    auto *envelope_block = reinterpret_cast<const J3DEnvelopeBlock *>(
        static_cast<const std::uint8_t *>(aligned->data()) + envelope);
    auto *indices = reinterpret_cast<const std::uint16_t *>(
        reinterpret_cast<const std::uint8_t *>(envelope_block) + envelope_block->mpWEvlpMixIndex);
    require(envelope_block->mpWEvlpMixIndex == 30 && indices[0] == 2 && indices[1] == 3,
            "packed envelope indices must move into aligned padding without losing values");
    require(repacked[envelope + 29] == 0 && repacked[envelope + 30] == 2,
            "envelope repacking mutated the original");
    auto counts = bytes;
    put32(counts, 32 + 12, 44);
    put32(counts, 32 + 16, 60);
    (void)native_model_resource({counts.data(), counts.size()});
    auto hierarchy = 32 + ByteView(bytes.data(), bytes.size()).be32(32 + 20);
    auto invalid_parent = bytes;
    put16(invalid_parent, hierarchy, 0x11);
    bool rejected_parent = false;
    try {
        (void)native_model_resource({invalid_parent.data(), invalid_parent.size()});
    } catch (const std::exception &) {
        rejected_parent = true;
    }
    require(rejected_parent, "root-level material would dereference a null parent joint");
    std::fill(bytes.begin(), bytes.end(), 0);
    require(header->mMagic1 == 0x4a334432, "normalized model borrows original storage");
    std::cout << "original model normalized bytes=" << r->bytes << " GPU_regions=" << r->regions.size()
              << "\n";
}
} // namespace
int main(int argc, char **argv) {
    try {
        for (std::size_t n = 0; n < 32; ++n) {
            std::uint8_t b[32]{};
            bool rejected = false;
            try {
                (void)native_model_resource({b, n});
            } catch (const std::exception &) {
                rejected = true;
            }
            require(rejected, "short header accepted");
        }
        texture_srt_assignment();
        synthetic();
        heap_disposal();
        if (argc == 2)
            corpus(argv[1]);
        else
            require(argc == 1, "usage: model storage test [original model]");
        std::cout << "native J3D model storage tests passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
