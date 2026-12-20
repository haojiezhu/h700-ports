// The SDK's AI functions, on the model in ai.cpp. Ports whose SDK takes host pointers bind the
// model themselves (starlet::ai_model).
#include "starlet/ai/ai.hpp"

#include "starlet/ai/platform.hpp"
#include "starlet/sdk/ai.h"

#include <atomic>
#include <cstdio>

using namespace starlet::sdk;

namespace {

u32 stream_state = AI_STREAM_STOP;
u8 stream_volume_left = 0, stream_volume_right = 0;
std::atomic<bool> warned_stream{false};

}

extern "C" {

void AIInit(u8*) { starlet::ai::initialize(); }

BOOL AICheckInit() { return starlet::ai::initialized(); }

// As the SDK: AIInit initializes again afterwards; the DMA and the output keep running.
void AIReset() { starlet::ai::reset(); }

AIDCallback AIRegisterDMACallback(AIDCallback callback) { return starlet::ai::register_dma_callback(callback); }

void AIInitDMA(u32 start_addr, u32 length) {
    void* samples = starlet::ai::platform::hardware_to_native(start_addr, length);
    if (!samples) {
        char message[128];
        std::snprintf(message, sizeof message, "AI DMA from 0x%08x (0x%x bytes) outside the game's memory", start_addr, length);
        starlet::ai::platform::panic(message);
    }
    starlet::ai::init_dma(samples, length, start_addr);
}

void AIStartDMA() { starlet::ai::start_dma(); }
void AIStopDMA() { starlet::ai::stop_dma(); }
BOOL AIGetDMAEnableFlag() { return starlet::ai::dma_running(); }
u32 AIGetDMAStartAddr() { return starlet::ai::dma_start_address(); }
u32 AIGetDMALength() { return starlet::ai::dma_length(); }
u32 AIGetDMABytesLeft() { return starlet::ai::dma_bytes_left(); }
u32 AIGetDSPSampleRate() { return starlet::ai::sample_rate_selector(); }
void AISetDSPSampleRate(u32 rate) { starlet::ai::set_sample_rate(rate); }

// Disc audio streaming has no source here: the registers keep their values and the stream is silent.
void AISetStreamPlayState(u32 play) {
    if (play == AI_STREAM_START && !warned_stream.exchange(true, std::memory_order_relaxed))
        std::fprintf(stderr, "starlet: ai: disc audio streaming is not modelled; the stream stays silent\n");
    stream_state = play;
}

u32 AIGetStreamPlayState() { return stream_state; }
void AISetStreamVolLeft(u8 vol) { stream_volume_left = vol; }
void AISetStreamVolRight(u8 vol) { stream_volume_right = vol; }
u8 AIGetStreamVolLeft() { return stream_volume_left; }
u8 AIGetStreamVolRight() { return stream_volume_right; }

}
