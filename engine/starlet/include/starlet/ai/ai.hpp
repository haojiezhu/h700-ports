#pragma once

#include "starlet/host/audio_output.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace starlet::ai {

// The audio interface DMA. AIInit opens starlet::host::AudioOutput in pull mode at the selected
// rate; its thread plays the programmed blocks. When a block finishes the DMA latches the block
// programmed after it and raises the AI interrupt on the guest CPU, so the game's audio runs at the
// device's playback rate. Nothing programmed within 12 ms of a block's end: the DMA replays the
// last block, as the hardware does when software is late. Without a device a silent clock pulls.

// The device rate for an AI sample-rate selector: the console's 32028.5 and 48043 Hz, rounded.
unsigned output_rate(std::uint32_t selector);

// AIInitDMA with a host pointer (AIInitDMA takes a guest address). The block is native s16 stereo,
// right channel first, 32-byte aligned and a multiple of 32 bytes; it is copied when programmed.
void init_dma(const void* data, std::uint32_t bytes);
// As above; start_address is what AIGetDMAStartAddr returns.
void init_dma(const void* data, std::uint32_t bytes, std::uint32_t start_address);

// The SDK's AI functions as the model behind them (ai_sdk.cpp binds them to the guest's
// addresses). A port whose SDK passes host pointers binds them itself on starlet::ai_model.
using DmaCallback = void (*)();
void initialize();                                     // AIInit
bool initialized();                                    // AICheckInit
void reset();                                          // AIReset
DmaCallback register_dma_callback(DmaCallback);        // AIRegisterDMACallback
void start_dma();                                      // AIStartDMA
void stop_dma();                                       // AIStopDMA
bool dma_running();                                    // AIGetDMAEnableFlag
std::uint32_t dma_start_address();                     // AIGetDMAStartAddr
std::uint32_t dma_length();                            // AIGetDMALength
std::uint32_t dma_bytes_left();                        // AIGetDMABytesLeft
std::uint32_t sample_rate_selector();                  // AIGetDSPSampleRate
void set_sample_rate(std::uint32_t selector);          // AISetDSPSampleRate
// Stops the DMA, drops the callback and closes the output: no callback runs after it returns.
// AIInit opens the output again.
void shutdown();

// On: the AI interrupt is a latch as on the console, so blocks that finish before the guest takes
// it raise no other. Off (the default): each finished block queues its own interrupt and a late
// guest catches up on them, which the AX mixer relies on. A JASystem game needs it on: its audio
// thread's 16-message queue overflows on a long stall and drops the DSP's frame message.
void latch_interrupts(bool on);

// Development: records what the DMA plays to a 16-bit stereo WAV at the AI rate. Before AIInit.
void set_capture(const char* path);

struct Stats {
    bool running = false;
    unsigned sample_rate = 0;
    std::uint64_t frames = 0;       // frames played while the DMA ran
    std::uint64_t completions = 0;  // blocks finished
    // Blocks that found nothing newly programmed, those that then replayed the previous block,
    // and the time spent waiting for the game.
    std::uint64_t waits = 0, repeats = 0, wait_us = 0;
    starlet::host::AudioStats output;
};
Stats stats();
// Why no audio device is open, empty while one is.
std::string device_error();

}
