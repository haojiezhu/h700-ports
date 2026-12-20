#include "assets/ibnk.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_game_memory.hpp"
#include <JSystem/JAudio2/JASBNKParser.hpp>
#include <JSystem/JAudio2/JASBasicBank.hpp>
#include <JSystem/JAudio2/JASDrumSet.hpp>
#include <JSystem/JAudio2/JASInstRand.hpp>
#include <JSystem/JAudio2/JASInstSense.hpp>
#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
namespace {
using Buffer = std::vector<u8>;
using galaxy::assets::ByteView;
void require(bool ok, const char *why) {
    if (!ok) {
        std::fprintf(stderr, "IBNK: %s\n", why);
        std::abort();
    }
}
void put(Buffer &b, std::size_t at, u32 v) {
    for (unsigned i = 0; i < 4; ++i)
        b.at(at + i) = v >> (24 - i * 8);
}
void word(Buffer &b, u32 v) {
    auto at = b.size();
    b.resize(at + 4);
    put(b, at, v);
}
Buffer fixture() {
    Buffer b(32);
    put(b, 0, 0x49424e4b);
    put(b, 8, 73);
    put(b, 12, 1);
    word(b, 0x454e5654);
    word(b, 12);
    word(b, 0x000f0000);
    word(b, 0x1234000f);
    word(b, 0x0000abcd);
    word(b, 0x4f534354);
    word(b, 32);
    word(b, 1);
    word(b, 0x4f736320);
    word(b, 0x01000000);
    word(b, 0x3f800000);
    word(b, 0);
    word(b, 6);
    word(b, 0x3f000000);
    word(b, 0x3e800000);
    auto list = b.size();
    word(b, 0x4c495354);
    word(b, 0);
    word(b, 2);
    auto first = b.size();
    word(b, 0);
    auto second = b.size();
    word(b, 0);
    put(b, first, b.size());
    word(b, 0x496e7374);
    word(b, 1);
    word(b, 0);
    word(b, 0);
    word(b, 1);
    word(b, 0x7f000000);
    word(b, 2);
    word(b, 0x3f000000);
    word(b, 0x00003456);
    word(b, 0x3f000000);
    word(b, 0x40000000);
    word(b, 0x7f000000);
    word(b, 9);
    word(b, 0x3f800000);
    word(b, 0x3f800000);
    word(b, 0x3f000000);
    word(b, 0x40000000);
    put(b, second, b.size());
    word(b, 0x50657263);
    word(b, 1);
    auto map = b.size();
    word(b, 0);
    put(b, map, b.size());
    word(b, 0x506d6170);
    word(b, 0x3f400000);
    word(b, 0x3f000000);
    word(b, 0x40001234);
    word(b, 0);
    word(b, 1);
    word(b, 0x7f000000);
    word(b, 7);
    word(b, 0x40000000);
    word(b, 0x40400000);
    put(b, list + 4, b.size() - list - 8);
    put(b, 4, b.size());
    return b;
}
template <class F> void rejected(F fn, const char *why) {
    bool caught = false;
    try {
        fn();
    } catch (const galaxy::assets::AssetError &) {
        caught = true;
    }
    require(caught, why);
}
void points(const JASOscillator::Point *p, const std::vector<galaxy::assets::EnvelopePoint> &source) {
    require(bool(p) == !source.empty(), "envelope pointer lifetime");
    for (std::size_t i = 0; i < source.size(); ++i)
        require(p[i]._0 == source[i].command && p[i]._2 == source[i].time && p[i]._4 == source[i].value,
                "native signed envelope points");
}
void effects(JASPtrList<JASInstEffect> &actual, const std::vector<galaxy::assets::BankEffect> &source) {
    auto *it = actual.begin();
    for (const auto &e : source) {
        require(it, "effect exists");
        if (e.random) {
            auto *p = dynamic_cast<JASInstRand *>(it->get());
            require(p && p->mType == e.target && p->mBaseValue == e.first && p->mRange == e.second,
                    "random effect metadata");
        } else {
            auto *p = dynamic_cast<JASInstSense *>(it->get());
            require(p && p->mType == e.target && p->mSenseType == e.sense && p->mMaxPoint == e.pivot &&
                        p->mStartLvl == e.first && p->mEndLvl == e.second,
                    "sense effect metadata");
        }
        it = it->getNext();
    }
    require(!it, "no extra effects");
}
template <class V> void velocities(const V *actual, const std::vector<galaxy::assets::BankVelocity> &source) {
    for (std::size_t i = 0; i < source.size(); ++i)
        require(actual[i]._0 == source[i].high && actual[i]._4 == source[i].wave &&
                    actual[i].mVolume == source[i].volume && actual[i].mPitch == source[i].pitch,
                "native velocity regions");
}
unsigned program_count = 0, oscillator_count = 0, drum_count = 0;
void check(const void *bytes, JKRHeap *root, bool synthetic = false) {
    const auto data = galaxy::assets::read_ibnk(galaxy::compat::audio_resource_view(bytes));
    require(JASBNKParser::getBankNumber(bytes) == data.number, "big-endian SDK bank number");
    auto *heap = JKRExpHeap::create(2 << 20, root, false);
    require(heap, "isolated actual bank heap");
    auto *bank = JASBNKParser::createBasicBank(bytes, heap);
    require(bank && !bank->getWaveBank(), "real primary bank factory does not invent wave readiness");
    for (unsigned i = 0; i < 240; ++i) {
        auto *inst = bank->getInst(i);
        if (i >= data.programs.size() || !data.programs[i]) {
            require(!inst, "empty program initialized across full native pointer array");
            continue;
        }
        ++program_count;
        const auto &source = *data.programs[i];
        if (!source.percussion) {
            auto *p = dynamic_cast<JASBasicInst *>(inst);
            require(p && p->mVolume == source.volume && p->mPitch == source.pitch &&
                        p->getKeyRegionCount() == source.keys.size(),
                    "basic instrument fields");
            effects(p->mEffects, source.effects);
            for (unsigned j = 0; j < 2; ++j) {
                if (j >= source.oscillators.size()) {
                    require(!p->mOscillatorData[j], "unused oscillator null");
                    continue;
                }
                ++oscillator_count;
                auto *osc = p->mOscillatorData[j];
                const auto &v = data.oscillators[source.oscillators[j]];
                require(osc && osc->mTarget == v.target && osc->_04 == v.rate && osc->mScale == v.scale &&
                            osc->_14 == v.vertex,
                        "native oscillator metadata");
                points(osc->mTable, v.attack);
                points(osc->rel_table, v.release);
            }
            for (std::size_t j = 0; j < source.keys.size(); ++j) {
                auto *key = p->getKeyRegion(j);
                const auto &v = source.keys[j];
                require(key->getHighKey() == v.high && key->getVeloRegionCount() == v.velocities.size(),
                        "key region metadata");
                velocities(key->mVelomap, v.velocities);
            }
        } else {
            auto *p = dynamic_cast<JASDrumSet *>(inst);
            require(p, "percussion instrument type");
            for (unsigned j = 0; j < 128; ++j) {
                auto *drum = p->mPercArray[j];
                if (!source.drums[j]) {
                    require(!drum, "empty drum slot");
                    continue;
                }
                ++drum_count;
                const auto &d = *source.drums[j];
                require(drum && drum->mVolume == d.volume && drum->mPitch == d.pitch && drum->mPan == d.pan &&
                            drum->mRelease == d.release && drum->getVeloRegionCount() == d.velocities.size(),
                        "percussion metadata");
                effects(drum->mEffects, d.effects);
                velocities(drum->mVelomap, d.velocities);
            }
        }
    }
    if (synthetic) {
        JASInstParam param;
        require(bank->getInstParam(0, 60, 30, &param) && param._18 == 0x3456 && param.mVolume == 0.25f &&
                    param.mPitch == 4.0f,
                "primary instrument produces correct playable wave/volume/pitch parameters");
        JASInstParam drum;
        require(bank->getInstParam(1, 0, 127, &drum) && drum._18 == 7 && drum.mVolume == 1.5f &&
                    drum.mPitch == 1.5f && drum.mDirectRelease == 0x1234,
                "primary percussion produces correct playable parameters");
    }
    heap->destroy();
}
struct Reader : JAUAudioArcInterpreter {
    JKRHeap *heap;
    unsigned banks = 0;
    explicit Reader(JKRHeap *h) : heap(h) {}
    void readWS(u32, const void *, u32) override {}
    void readBNK(u32 slot, const void *p) override {
        try {
            check(p, heap);
            ++banks;
        } catch (const std::exception &e) {
            std::fprintf(stderr, "IBNK slot=%u: %s\n", slot, e.what());
            throw;
        }
    }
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
};
void corpus(const char *path, JKRHeap *heap) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    require(bool(f), "corpus open");
    auto n = f.tellg();
    require(n > 0 && n < 32 * 1024 * 1024, "corpus size");
    Buffer input(static_cast<std::size_t>(n));
    f.seekg(0);
    require(bool(f.read(reinterpret_cast<char *>(input.data()), input.size())), "corpus read");
    auto bytes = galaxy::assets::is_yaz0(ByteView(input.data(), input.size()))
                     ? galaxy::assets::decompress_yaz0(ByteView(input.data(), input.size()), 32 * 1024 * 1024)
                     : galaxy::assets::Bytes(std::move(input));
    Reader reader(heap);
    require(reader.parse(bytes.data(), bytes.size()) && reader.banks > 0,
            "actual BAA dispatch into native IBNK factory");
    std::printf(
        "original IBNK banks=%u total programs=%u oscillator references=%u drums=%u; no DSP playback claim\n",
        reader.banks, program_count, oscillator_count, drum_count);
}
} // namespace
int main(int argc, char **argv) {
    galaxy::compat::HostAllocationScope host;
    JKRFileLoader::initializeVolumeList();
    auto bytes = fixture();
    auto data = galaxy::assets::read_ibnk(ByteView(bytes.data(), bytes.size()));
    require(data.number == 73 && data.programs.size() == 2 && data.oscillators.size() == 1,
            "synthetic metadata");
    for (std::size_t n = 0; n < bytes.size(); ++n)
        rejected([&] { galaxy::assets::read_ibnk(ByteView(bytes.data(), n)); }, "truncated source");
    for (auto [at, value] : std::initializer_list<std::pair<std::size_t, u32>>{{0, 0},
                                                                               {4, 16},
                                                                               {12, 0},
                                                                               {60, 65537},
                                                                               {104, 241},
                                                                               {108, UINT32_MAX},
                                                                               {120, 3},
                                                                               {128, 0x7fc00000}}) {
        auto bad = bytes;
        put(bad, at, value);
        rejected([&] { galaxy::assets::read_ibnk(ByteView(bad.data(), bad.size())); },
                 "malformed resource rejected");
    }
    auto short_header = bytes;
    put(short_header, 4, short_header.size() - 4);
    require(galaxy::assets::read_ibnk(ByteView(short_header.data(), short_header.size())).programs.size() == 2,
            "final chunk can extend the primary chunk-start bound inside a live parent");
    rejected([&] { galaxy::assets::read_ibnk(ByteView(short_header.data(), short_header.size() - 4)); },
             "final chunk must still fit its actual source span");
    auto padding = bytes;
    padding.resize(padding.size() + 4);
    put(padding, 4, padding.size());
    require(galaxy::assets::read_ibnk(ByteView(padding.data(), padding.size())).number == 73,
            "original zero terminal padding");
    padding.back() = 1;
    rejected([&] { galaxy::assets::read_ibnk(ByteView(padding.data(), padding.size())); },
             "nonzero terminal padding rejected");
    alignas(64) static std::array<u8, 8 << 20> primary;
    alignas(64) static std::array<u8, 32 << 20> secondary;
    require(galaxy::platform::configure_game_arenas(primary.data(), primary.size(), secondary.data(),
                                                    secondary.size()),
            "game arenas");
    galaxy::platform::create_game_root_heaps();
    auto *root = JKRHeap::sRootHeap;
    {
        galaxy::compat::AudioResourceScope scope(ByteView(bytes.data(), bytes.size()));
        check(bytes.data(), root, true);
    }
    if (argc == 3 && !std::strcmp(argv[1], "--corpus"))
        corpus(argv[2], root);
    else
        require(argc == 1, "usage: native_ibnk_test [--corpus SMR.szs]");
    root->destroy();
    require(galaxy::platform::release_game_arenas(), "game arena teardown");
    std::puts("bounded IBNK v1 and real primary instrument objects passed");
}
