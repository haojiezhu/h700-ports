#include "assets/wsys.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_dvd.hpp"
#include "platform/native_game_memory.hpp"
#include <JSystem/JAudio2/JASHeapCtrl.hpp>
#include <JSystem/JAudio2/JASSimpleWaveBank.hpp>
#include <JSystem/JAudio2/JASWSParser.hpp>
#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <unistd.h>

namespace {
using Buffer = std::vector<u8>;
using galaxy::assets::ByteView;
void require(bool ok, const char *why) {
    if (!ok) {
        std::fprintf(stderr, "WSYS: %s\n", why);
        std::abort();
    }
}
void put(Buffer &b, std::size_t at, u32 v) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(at + i) = v >> (24 - i * 8);
}
std::size_t block(Buffer &b, std::size_t size) {
    auto at = b.size();
    b.resize(at + size);
    return at;
}
Buffer fixture(unsigned groups = 1) {
    Buffer b(24);
    put(b, 0, 0x57535953);
    auto winf = block(b, 8 + groups * 4), wbct = block(b, 12 + groups * 4);
    put(b, 16, winf);
    put(b, 20, wbct);
    put(b, winf, 0x57494e46);
    put(b, winf + 4, groups);
    put(b, wbct, 0x57424354);
    put(b, wbct + 8, groups);
    for (unsigned g = 0; g < groups; ++g) {
        auto arc = block(b, 0x78), scene = block(b, 16), ctrl = block(b, 12), wave = block(b, 0x24),
             id = block(b, 4);
        put(b, winf + 8 + 4 * g, arc);
        put(b, wbct + 12 + 4 * g, scene);
        std::memcpy(b.data() + arc, "missing.aw", 11);
        put(b, arc + 0x70, 1);
        put(b, arc + 0x74, wave);
        put(b, scene, 0x53434e45);
        put(b, scene + 12, ctrl);
        put(b, ctrl, 0x432d4446);
        put(b, ctrl + 4, 1);
        put(b, ctrl + 8, id);
        put(b, id, 2 + g * 3);
        b[wave + 1] = 3;
        b[wave + 2] = 60;
        put(b, wave + 4, 0x46ac4400);
        put(b, wave + 8, 0x12345678);
        put(b, wave + 12, 32);
        put(b, wave + 16, 1);
        put(b, wave + 20, 0xffffffff);
        put(b, wave + 24, 0x1020304);
        put(b, wave + 28, 0x11223344);
        b[wave + 32] = 0x80;
        b[wave + 33] = 1;
        b[wave + 34] = 0x7f;
        b[wave + 35] = 0xfe;
    }
    put(b, 4, b.size());
    return b;
}
template <class F> void rejected(F fn, const char *reason) {
    bool caught = false;
    try {
        fn();
    } catch (const galaxy::assets::AssetError &) {
        caught = true;
    }
    require(caught, reason);
}
void metadata() {
    auto bytes = fixture(2);
    auto decoded = galaxy::assets::read_wsys(ByteView(bytes.data(), bytes.size()));
    require(decoded.groups.size() == 2 && decoded.table_size == 6, "groups and sparse IDs");
    auto &w = decoded.groups[0].waves[0];
    require(w.id == 2 && w.format == 3 && w.base_key == 60 && w.rate == 22050 && w.start == 0x12345678 &&
                w.length == 32 && w.loop && w.loop_start == -1 && w.loop_end == 0x1020304 &&
                w.samples == 0x11223344 && w.last == -32767 && w.penultimate == 32766,
            "canonical big-endian integers, signed history, float and loop flag");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        rejected([&] { galaxy::assets::read_wsys(ByteView(bytes.data(), n)); }, "truncated declared source");
    for (auto at : {0u, 16u, 20u}) {
        auto bad = bytes;
        put(bad, at, 0xffffffff);
        rejected([&] { galaxy::assets::read_wsys(ByteView(bad.data(), bad.size())); },
                 "invalid tag/root offsets");
    }
    const auto view = ByteView(bytes.data(), bytes.size());
    const auto winf = view.be32(16), wbct = view.be32(20), arc = view.be32(winf + 8),
               scene = view.be32(wbct + 12), ctrl = view.be32(scene + 12), wave = view.be32(arc + 0x74),
               id = view.be32(ctrl + 8);
    for (auto [at, value] : std::initializer_list<std::pair<std::size_t, u32>>{{wbct + 8, 33},
                                                                               {winf + 4, 1},
                                                                               {ctrl + 4, 65536},
                                                                               {arc + 0x70, 0},
                                                                               {wave + 4, 0x7fc00000},
                                                                               {id, 65535},
                                                                               {arc + 0x74, UINT32_MAX},
                                                                               {ctrl + 8, 0}}) {
        auto bad = bytes;
        put(bad, at, value);
        rejected([&] { galaxy::assets::read_wsys(ByteView(bad.data(), bad.size())); },
                 "malformed bounded metadata");
    }
    auto bad = bytes;
    std::memset(bad.data() + arc, 'x', 0x70);
    rejected([&] { galaxy::assets::read_wsys(ByteView(bad.data(), bad.size())); },
             "unterminated archive filename");
    rejected([] { galaxy::compat::audio_resource_view(reinterpret_cast<void *>(1)); },
             "unknown source never dereferenced");
    {
        galaxy::compat::AudioResourceScope outer(view);
        require(galaxy::compat::audio_resource_view(bytes.data() + wave).size() == bytes.size() - wave,
                "interior source bounded by live parent");
        {
            auto other = fixture();
            galaxy::compat::AudioResourceScope inner(ByteView(other.data(), other.size()));
            require(galaxy::compat::audio_resource_view(bytes.data()).size() == bytes.size(),
                    "nested parse retains outer source");
        }
    }
    rejected([&] { galaxy::compat::audio_resource_view(bytes.data()); }, "expired parse scope not retained");
}
void compare(const JASWaveInfo &a, const galaxy::assets::WaveMetadata &w) {
    require(a.mFormat == w.format && a.mBaseKey == w.base_key && a.mSampleRate == w.rate &&
                a.mAWStartOffs == w.start && a.mAWLength == w.length && bool(a.mLoopFlags) == w.loop &&
                a.mSampleLoopStart == w.loop_start && a.mSampleLoopEnd == w.loop_end &&
                a.mSampleCount == w.samples && a.mpLastSample == w.last && a.mpPenultSample == w.penultimate,
            "all primary JAS wave fields decoded");
    require(a._24 && *a._24 == 0, "real archive load flag remains not-ready");
}
unsigned checked_waves = 0;
void check_bank(const void *source, JKRHeap *heap) {
    const auto data = galaxy::assets::read_wsys(galaxy::compat::audio_resource_view(source));
    std::unique_ptr<JASWaveBank> bank(JASWSParser::createWaveBank(source, heap));
    require(bank && bank->getArcCount() == data.groups.size(), "actual primary native bank factory");
    require(JASWSParser::getGroupCount(source) == data.groups.size(), "SDK group count");
    if (data.groups.size() == 1) {
        auto *simple = dynamic_cast<JASSimpleWaveBank *>(bank.get());
        require(simple && simple->mWaveTableSize == data.table_size, "simple bank selected");
        for (const auto &w : data.groups[0].waves) {
            auto *handle = simple->getWaveHandle(w.id);
            require(handle, "wave handle");
            compare(*handle->getWaveInfo(), w);
            require(handle->getWavePtr() == 0, "unloaded wave has no ARAM pointer");
            ++checked_waves;
        }
    } else {
        auto *basic = dynamic_cast<JASBasicWaveBank *>(bank.get());
        require(basic && basic->mHandleCount == data.table_size, "multi-group basic bank selected");
        for (std::size_t g = 0; g < data.groups.size(); ++g) {
            auto *group = basic->getWaveGroup(g);
            require(group->getWaveCount() == data.groups[g].waves.size(), "group wave count");
            for (std::size_t i = 0; i < data.groups[g].waves.size(); ++i) {
                auto &w = data.groups[g].waves[i];
                require(group->getWaveID(i) == w.id, "group wave ID");
                compare(*group->mCtrlWaveArray[i].mWaveHandle.getWaveInfo(), w);
                ++checked_waves;
            }
        }
    }
    for (unsigned i = 0; i < bank->getArcCount(); ++i)
        require(bank->getWaveArc(i)->getStatus() == 0, "factory does not mark archive loaded");
}
struct Reader : JAUAudioArcInterpreter {
    JKRHeap *heap;
    unsigned banks = 0;
    explicit Reader(JKRHeap *h) : heap(h) {}
    void readBNK(u32, const void *) override {}
    void readBSC(const void *, u32) override {}
    void readBST(const void *, u32) override {}
    void readBSTN(const void *, u32) override {}
    void readBMS(u32, const void *, u32) override {}
    void readBMS_fromArchive(u32) override {}
    void newVoiceBank(u32, u32) override {}
    void newDynamicSeqBlock(u32) override {}
    void readBSFT(const void *) override {}
    void readMaxSeCategory(int, int, int) override {}
    void beginBNKList(u32, u32) override {}
    void endBNKList() override {}
    void readWS(u32, const void *p, u32) override {
        check_bank(p, heap);
        ++banks;
    }
};
void corpus(const char *path, JKRHeap *heap) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    require(bool(file), "corpus open");
    auto n = file.tellg();
    require(n > 0 && n < 32 * 1024 * 1024, "corpus size");
    Buffer input(static_cast<std::size_t>(n));
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char *>(input.data()), input.size())), "corpus read");
    auto bytes = galaxy::assets::is_yaz0(ByteView(input.data(), input.size()))
                     ? galaxy::assets::decompress_yaz0(ByteView(input.data(), input.size()), 32 * 1024 * 1024)
                     : galaxy::assets::Bytes(std::move(input));
    Reader reader(heap);
    require(reader.parse(bytes.data(), bytes.size()) && reader.banks > 0,
            "actual BAA dispatch into native WSYS factories");
    std::printf("original WSYS banks=%u checked_wave_records=%u; no archive loading or game-sound claim\n",
                reader.banks, checked_waves);
}
} // namespace
int main(int argc, char **argv) {
    galaxy::compat::HostAllocationScope host;
    JKRFileLoader::initializeVolumeList();
    metadata();
    alignas(64) static std::array<u8, 8 << 20> primary;
    alignas(64) static std::array<u8, 32 << 20> secondary;
    require(galaxy::platform::configure_game_arenas(primary.data(), primary.size(), secondary.data(),
                                                    secondary.size()),
            "game arenas");
    galaxy::platform::create_game_root_heaps();
    auto *root = JKRHeap::sRootHeap;
    JASKernel::sSystemHeap = root;
    char tmp[] = "/tmp/galaxy-wsys-XXXXXX";
    require(mkdtemp(tmp), "empty disc directory");
    Buffer fst(13);
    fst[0] = 1;
    fst[11] = 1;
    {
        galaxy::platform::DiscFilesystem disc(galaxy::assets::Bytes(std::move(fst)), tmp);
        galaxy::platform::start_native_dvd(disc);
        for (unsigned groups : {1u, 2u}) {
            auto bytes = fixture(groups);
            galaxy::compat::AudioResourceScope scope(ByteView(bytes.data(), bytes.size()));
            check_bank(bytes.data(), root);
            if (groups == 2)
                require(!JASWSParser::createSimpleWaveBank(bytes.data(), root),
                        "simple factory rejects multiple groups");
        }
        if (argc == 3 && !std::strcmp(argv[1], "--corpus"))
            corpus(argv[2], root);
        else
            require(argc == 1, "usage: native_wsys_test [--corpus SMR.szs]");
        galaxy::platform::stop_native_dvd();
    }
    require(!rmdir(tmp), "fixture removal");
    JASKernel::sSystemHeap = nullptr;
    root->destroy();
    require(galaxy::platform::release_game_arenas(), "game arena teardown");
    std::puts("bounded WSYS and actual primary native wave-bank factories passed");
}
