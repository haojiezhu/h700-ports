#include "platform/native_dsp.hpp"
#include "platform/native_game_memory.hpp"
#include <JSystem/JAudio2/JASChannel.hpp>
#include <JSystem/JAudio2/JASDSPInterface.hpp>
#include <JSystem/JAudio2/JASHeapCtrl.hpp>
#include <JSystem/JAudio2/JASWaveInfo.hpp>
#include <JSystem/JAudio2/dspproc.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <revolution/aralt.h>
#include <revolution/dsp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

namespace {
void require(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "native DSP: %s\n", why);
        std::abort();
    }
}

std::atomic<unsigned> blocks{0};

// As JASAudioThread::DSPCallback, on the DSP interrupt thread.
void callback(void*) {
    while (DSPCheckMailFromDSP() == 0) {
    }
    const u32 mail = DSPReadMailFromDSP();
    require(mail >> 16 == 0xF355, "audio mail follows the sync interrupt");
    if ((mail & 0xFF00) == 0xFF00)
        blocks.fetch_add(1);
    else
        JASDsp::finishWork(mail);
}

void wait_blocks(unsigned count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (blocks.load() < count) {
        require(std::chrono::steady_clock::now() < deadline, "DSP block end");
        std::this_thread::yield();
    }
}

// Renders subframes the way the audio thread drives them; the following acknowledged command
// orders after the frame end, so the output is complete on return.
void render(unsigned subframes, s16* left, s16* right) {
    const unsigned first = blocks.load();
    JASDsp::syncFrame(subframes, galaxy::platform::dsp_address(left), galaxy::platform::dsp_address(right));
    for (unsigned block = 0; block < subframes; ++block) {
        for (unsigned group = 0; group < 4; ++group) JASDsp::releaseHalt(group);
        wait_blocks(first + block + 1);
    }
    DsetVARAM(galaxy::platform::dsp_address(JKRHeap::getAltAramStartAdr()));
}

template <class T> T* allocate(unsigned count) {
    auto* p = static_cast<T*>(JASDram->alloc(sizeof(T) * count, 32));
    require(p, "test buffer in the audio heap");
    return p;
}
} // namespace

int main() {
    alignas(64) static std::array<u8, 8 << 20> primary;
    alignas(64) static std::array<u8, 32 << 20> secondary;
    require(galaxy::platform::configure_game_arenas(primary.data(), primary.size(), secondary.data(), secondary.size()),
            "game arenas");
    galaxy::platform::create_game_root_heaps();
    ARInit(nullptr, 0);
    JASDram = JKRSolidHeap::create(1 << 20, JKRHeap::sRootHeap, false);
    require(JASDram, "audio heap");

    JASDsp::boot(callback);
    JASDsp::initBuffer();
    JASDsp::setDSPMixerLevel(1.0f);

    static_assert(sizeof(JASDsp::TChannel) == 0x180);
    static_assert(sizeof(JASChannel::MixConfig) == 2);
    for (auto value : std::array<std::array<u16, 4>, 4>{{{{0x150, 1, 5, 0}}, {{0x210, 2, 1, 0}}, {{0x352, 3, 5, 2}}, {{0x412, 4, 1, 2}}}}) {
        JASChannel::MixConfig config;
        config.whole = value[0];
        require(config.upper() == value[1] && config.lower0() == value[2] && config.lower1() == value[3],
                "mixer route, pan and effect nibbles read natively");
    }
    const auto before = JASDsp::CH_BUF[0];
    for (unsigned method = 0; method < 4; ++method) {
        bool invalid = false;
        try {
            if (method == 0) JASDsp::CH_BUF[0].setMixerInitVolume(6, 0x1234);
            if (method == 1) JASDsp::CH_BUF[0].setMixerVolume(6, 0x1234);
            if (method == 2) JASDsp::CH_BUF[0].setBusConnect(6, 1);
            if (method == 3) JASDsp::CH_BUF[0].setBusConnect(0, 12);
        } catch (const std::invalid_argument&) {
            invalid = true;
        }
        require(invalid && std::memcmp(&before, &JASDsp::CH_BUF[0], sizeof(before)) == 0,
                "invalid mixer indices reject before touching the channel");
    }

    constexpr unsigned frame = 7 * 80;
    s16* left = allocate<s16>(frame + 2);
    s16* right = allocate<s16>(frame + 2);
    for (unsigned i = 0; i < frame + 2; ++i) left[i] = 1234, right[i] = -1234;
    render(7, left + 1, right + 1);
    require(blocks.load() == 7, "one block end per subframe");
    for (unsigned i = 1; i <= frame; ++i) require(left[i] == 0 && right[i] == 0, "idle stereo silence");
    require(left[0] == 1234 && left[frame + 1] == 1234 && right[0] == -1234 && right[frame + 1] == -1234,
            "output stays within the frame");

    JASDsp::FxlineConfig_ config{1, 0, 0, 0x7000, 1, 0, 0, 64, {0, 0x1000, 0, 0, 0, 0, 0x3fff, 0}};
    for (unsigned line = 0; line < 4; ++line) JASDsp::setFXLine(line, allocate<s16>(64 * 80), &config);
    render(7, left + 1, right + 1);
    for (unsigned i = 1; i <= frame; ++i) require(left[i] == 0 && right[i] == 0, "silent effect lines stay silent");
    for (unsigned line = 0; line < 4; ++line) JASDsp::setFXLine(line, nullptr, nullptr);

    const u32 offset = ARAlloc(224);
    std::array<u8, 200> pcm;
    for (unsigned i = 0; i < 100; ++i) {
        const unsigned value = (i + 1) * 101;
        pcm[i * 2] = u8(value >> 8);
        pcm[i * 2 + 1] = u8(value);
    }
    ARStartDMA(0, reinterpret_cast<uintptr_t>(pcm.data()), offset, pcm.size());
    auto& channel = JASDsp::CH_BUF[0];
    channel.init();
    channel.setFilterMode(0);
    JASWaveInfo info{};
    info.mFormat = 3;
    info.mLoopFlags = 0;
    info.mSampleCount = 100;
    channel.setWaveInfo(info, offset, 0);
    channel.setPitch(4096);
    for (unsigned bus = 0; bus < 6; ++bus) {
        channel.setBusConnect(bus, 0);
        channel.setMixerInitVolume(bus, 0);
    }
    channel.setBusConnect(0, 1);
    channel.setBusConnect(1, 2);
    channel.setMixerInitVolume(0, 16384);
    channel.setMixerInitVolume(1, -16384);
    channel.playStart();
    galaxy::platform::dsp_memory_fence(&channel, sizeof(channel));
    render(2, left + 1, right + 1);
    int peak = 0;
    for (unsigned i = 1; i <= 160; ++i) {
        require(left[i] >= 0 && right[i] <= 0, "PCM voice keeps its routing and sign");
        peak = std::max<int>(peak, left[i]);
    }
    require(peak > 1000, "PCM voice reaches the output");
    require(channel.isFinish(), "finite voice reports its end");
    channel.replyFinishRequest();

    galaxy::platform::shutdown_native_dsp();
    std::puts("native DSP: ok");
    return 0;
}
