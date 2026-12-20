#include "starlet/ai/ai.hpp"

#include "starlet/ai/platform.hpp"
#include "starlet/sdk/ai.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

using namespace starlet::sdk;

namespace starlet::ai {
namespace {

using Clock = std::chrono::steady_clock;

// How long a finished block waits for the game to program the next one before the DMA replays
// the previous block.
constexpr auto late_wait = std::chrono::milliseconds(12);

[[noreturn]] void fail(const char* message, unsigned a = 0, unsigned b = 0) {
    std::fprintf(stderr, "starlet: ai: ");
    std::fprintf(stderr, message, a, b);
    std::fprintf(stderr, "\n");
    std::fflush(nullptr);
    std::abort();
}

// A programmed block, copied when it is programmed. Samples are right channel first.
struct Block {
    std::vector<std::int16_t> samples;
    std::size_t frames = 0;
};

struct Capture {
    char path[1024] = {};
    std::FILE* file = nullptr;
    unsigned rate = 0;
    std::uint32_t bytes = 0;

    void open(unsigned sample_rate) {
        if (!path[0] || (file && rate == sample_rate)) return;
        if (file) {
            std::fprintf(stderr, "starlet: ai: capture stops: the rate changed to %u Hz\n", sample_rate);
            std::fclose(file);
            file = nullptr;
            return;
        }
        if (bytes) return;
        file = std::fopen(path, "wb");
        if (!file) {
            std::fprintf(stderr, "starlet: ai: cannot write %s\n", path);
            return;
        }
        rate = sample_rate;
        header();
    }
    void write(const std::int16_t* samples, std::size_t frames) {
        if (!file) return;
        std::fwrite(samples, 4, frames, file);
        bytes += std::uint32_t(frames * 4);
        header();
        std::fseek(file, 0, SEEK_END);
    }
    void header() {
        auto le32 = [](std::uint8_t* p, std::uint32_t v) {
            for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(v >> (8 * i));
        };
        std::uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                              0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
        le32(h + 4, 36 + bytes);
        le32(h + 24, rate);
        le32(h + 28, rate * 4);
        le32(h + 40, bytes);
        std::fseek(file, 0, SEEK_SET);
        std::fwrite(h, 1, sizeof h, file);
        std::fflush(file);
    }
};

struct State {
    std::mutex mutex;
    std::condition_variable programmed;
    bool initialized = false;
    bool output_open = false;
    bool running = false;
    std::uint32_t selector = 0;
    unsigned rate = 0;
    std::uint32_t address = 0, length = 0;
    Block blocks[3];
    int active = -1, pending = -1;
    bool fresh = false;  // programmed since the last latch
    // AIINT, set by a finished block and cleared when the interrupt handler starts.
    bool interrupt_flag = false;
    bool latch_interrupts = false;
    std::size_t offset = 0;
    Stats stats{};
    Capture capture;
};
State state;

// The game's DMA callback runs as the AI interrupt.
DmaCallback dma_callback = nullptr;

void dma_interrupt() {
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.interrupt_flag = false;
    }
    if (dma_callback) dma_callback();
}

void pull(void*, std::int16_t* out, std::size_t frames) noexcept {
    auto& s = state;
    std::size_t written = 0;
    std::unique_lock<std::mutex> lock(s.mutex);
    while (written < frames && s.running) {
        const Block& block = s.blocks[s.active];
        const std::size_t count = std::min(frames - written, block.frames - s.offset);
        const std::int16_t* source = block.samples.data() + s.offset * 2;
        for (std::size_t i = 0; i < count; ++i) {
            out[(written + i) * 2] = source[i * 2 + 1];
            out[(written + i) * 2 + 1] = source[i * 2];
        }
        s.offset += count;
        written += count;
        s.stats.frames += count;
        if (s.offset < block.frames) continue;
        if (!s.fresh) {
            const auto start = Clock::now();
            ++s.stats.waits;
            s.programmed.wait_for(lock, late_wait, [&] { return s.fresh || !s.running; });
            s.stats.wait_us += std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
            if (!s.running) break;
            if (!s.fresh) ++s.stats.repeats;
        }
        s.active = s.pending;
        s.offset = 0;
        s.fresh = false;
        ++s.stats.completions;
        const bool raise = !(s.latch_interrupts && s.interrupt_flag);
        s.interrupt_flag = true;
        lock.unlock();
        if (raise) platform::raise_interrupt(dma_interrupt);
        lock.lock();
    }
    std::fill(out + written * 2, out + frames * 2, std::int16_t{0});
    s.capture.write(out, frames);
}

// Opens the device at the selector's rate. Called with the DMA stopped.
void open_output(State& s) {
    s.rate = output_rate(s.selector);
    s.capture.open(s.rate);
    platform::open_output(s.rate, pull, nullptr);
    s.output_open = true;
    const std::string error = platform::output_device_error();
    if (!error.empty()) std::fprintf(stderr, "starlet: ai: %s; a silent clock paces the DMA\n", error.c_str());
}

void resize_block(void* context) {
    auto* request = static_cast<std::pair<Block*, std::uint32_t>*>(context);
    request->first->samples.resize(request->second / 2);
}

// register_address is what AIGetDMAStartAddr returns: the guest's address, or the host pointer's low bits.
void program(const void* data, std::uint32_t bytes, std::uint32_t register_address) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    if (!data || (address & 31) || !bytes || (bytes & 31) || bytes > 0x7FFFu * 32)
        fail("invalid DMA block 0x%x (%u bytes)", register_address, bytes);
    auto& s = state;
    int free = 0;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        while (free == s.active || free == s.pending) ++free;
        s.address = register_address;
        s.length = bytes;
    }
    // Only the DMA's active and pending blocks are shared with the output thread.
    Block& block = s.blocks[free];
    if (block.samples.size() != bytes / 2) {
        std::pair<Block*, std::uint32_t> request{&block, bytes};
        platform::with_host_allocation(resize_block, &request);
    }
    platform::before_dma_read(data, bytes);
    std::memcpy(block.samples.data(), data, bytes);
    block.frames = bytes / 4;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pending = free;
        s.fresh = true;
    }
    s.programmed.notify_all();
}

}

unsigned output_rate(std::uint32_t selector) { return selector ? 48043 : 32028; }

void init_dma(const void* data, std::uint32_t bytes) {
    program(data, bytes, std::uint32_t(reinterpret_cast<std::uintptr_t>(data)));
}

void init_dma(const void* data, std::uint32_t bytes, std::uint32_t start_address) { program(data, bytes, start_address); }

void set_capture(const char* path) {
    if (state.initialized) fail("the capture is set after AIInit");
    std::snprintf(state.capture.path, sizeof state.capture.path, "%s", path ? path : "");
}

Stats stats() {
    Stats out;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        out = state.stats;
        out.running = state.running;
        out.sample_rate = state.rate;
    }
    out.output = platform::output_stats();
    return out;
}

std::string device_error() { return platform::output_device_error(); }

}

namespace starlet::ai {

void initialize() {
    auto& s = state;
    if (s.initialized) return;
    dma_callback = nullptr;
    s.selector = AI_SAMPLERATE_32KHZ;
    if (!s.output_open || s.rate != output_rate(s.selector)) open_output(s);
    s.initialized = true;
}

bool initialized() { return state.initialized; }

void reset() { state.initialized = false; }

void latch_interrupts(bool on) {
    std::lock_guard<std::mutex> lock(state.mutex);
    state.latch_interrupts = on;
}

DmaCallback register_dma_callback(DmaCallback callback) {
    const BOOL enabled = platform::disable_interrupts();
    const DmaCallback previous = dma_callback;
    dma_callback = callback;
    platform::restore_interrupts(enabled);
    return previous;
}

void start_dma() {
    auto& s = state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.initialized || s.pending < 0) fail("AIStartDMA before AIInit and AIInitDMA");
        if (s.running) return;
        s.running = true;
        s.active = s.pending;
        s.offset = 0;
        s.fresh = false;
    }
    s.programmed.notify_all();
}

void stop_dma() {
    auto& s = state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.running = false;
    }
    s.programmed.notify_all();
}

bool dma_running() {
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.running;
}

std::uint32_t dma_start_address() {
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.address;
}

std::uint32_t dma_length() {
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.length;
}

std::uint32_t dma_bytes_left() {
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.running) return 0;
    return std::uint32_t((state.blocks[state.active].frames - state.offset) * 4);
}

std::uint32_t sample_rate_selector() { return state.selector; }

void set_sample_rate(std::uint32_t rate) {
    auto& s = state;
    const std::uint32_t selector = rate ? AI_SAMPLERATE_48KHZ : AI_SAMPLERATE_32KHZ;
    if (selector == s.selector) return;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.running) fail("AISetDSPSampleRate(%u) while the DMA runs", rate);
    }
    s.selector = selector;
    if (s.initialized) open_output(s);
}

void shutdown() {
    auto& s = state;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.running = false;
        s.initialized = false;
    }
    s.programmed.notify_all();
    register_dma_callback(nullptr);
    if (s.output_open) platform::close_output();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.output_open = false;
    s.active = s.pending = -1;
    s.fresh = false;
    s.offset = 0;
    s.address = s.length = 0;
}

}
