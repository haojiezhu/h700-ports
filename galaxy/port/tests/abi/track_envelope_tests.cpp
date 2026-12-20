#include <JSystem/JAudio2/JASOscillator.hpp>
#include <JSystem/JAudio2/JASSeqParser.hpp>
#include <JSystem/JAudio2/JASTrack.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "track envelope: %s\n", why); std::abort(); } }
void big_endian(u8* out, s16 value) { out[0] = u8(u16(value) >> 8); out[1] = u8(value); }
}

int main() {
    alignas(JASTrack) static unsigned char storage[sizeof(JASTrack)];
    std::memset(storage, 0xa5, sizeof(storage));
    auto* track = ::new (storage) JASTrack;
    for (unsigned i = 0; i < 2; ++i) {
        const auto& osc = track->mOscParam[i];
        require(osc.mTarget == i && osc.mScale == 1.0f && osc._14 == 0.0f && !osc.mTable && !osc.rel_table && !osc.mBigEndianTable,
                "init restores whole default envelopes over stale track storage");
    }
    track->setOscScale(0, 3.0f);
    track->mOscParam[0]._14 = 0.25f;
    track->setOscAdsr(5, 1, 1, 32767, 3);
    require(track->mOscParam[0].mScale == 1.0f && track->mOscParam[0]._14 == 0.0f && track->mOscParam[0].mTable == track->mOscPoint &&
            !track->mOscParam[0].mBigEndianTable, "simple ADSR restores the whole default volume envelope");

    // Linear ramps to 0.5 over 10 ticks and to 1.0 over 20, then hold, as sequence bytes and as a native table.
    const std::array<JASOscillator::Point, 3> points{{{0, 10, 0x4000}, {0, 20, 0x7fff}, {0xe, 0, 0}}};
    std::array<u8, 64> sequence{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        big_endian(&sequence[16 + i * 6], points[i]._0);
        big_endian(&sequence[18 + i * 6], points[i]._2);
        big_endian(&sequence[20 + i * 6], points[i]._4);
    }
    const std::array<s16, 8> fir{0x7fff, -2, 0x1234, -0x4000, 5, 0, -32768, 0x0102};
    for (std::size_t i = 0; i < fir.size(); ++i) big_endian(&sequence[40 + i * 2], fir[i]);
    track->setSeqData(sequence.data(), 0);
    JASSeqParser parser;
    u32 env_args[2] = {1, 16};
    parser.cmdEnvSet(track, env_args);
    require(track->mOscParam[1].mBigEndianTable && track->mOscParam[1].mScale == 1.0f, "sequence envelope keeps its scale and byte order");
    const JASOscillator::Data native{1, 1.0f, points.data(), nullptr, 1.0f, 0.0f};
    JASOscillator from_sequence, from_bank;
    from_sequence.initStart(&track->mOscParam[1]);
    from_bank.initStart(&native);
    bool rose = false;
    for (unsigned tick = 0; tick < 40; ++tick) {
        require(from_sequence.getValue() == from_bank.getValue(), "sequence envelope follows the same curve as native points");
        rose |= from_sequence.getValue() > 0.6f;
        from_sequence.incCounter(1.0f);
        from_bank.incCounter(1.0f);
    }
    require(rose && from_sequence.isStop() == from_bank.isStop(), "sequence envelope reaches its second point and holds");

    u32 fir_args[1] = {40};
    parser.cmdFIRSet(track, fir_args);
    for (std::size_t i = 0; i < fir.size(); ++i) require(track->mFIR[i] == fir[i], "FIR coefficients read as big-endian sequence words");
    require((track->mFilterMode & 0x1f) == 8, "FIR selects the eight-tap filter");
    std::puts("track envelopes and FIR coefficients match their console values");
}
