// The AI DMA is starlet::ai's model. Galaxy binds it: the SDK passes host pointers, and the DMA
// callback runs on the output thread under the interrupt gate, as a console interrupt would.
#define STARLET_SDK_TYPES_ONLY
#include "starlet/ai/platform.hpp"
#undef STARLET_SDK_TYPES_ONLY
#include "starlet/ai/ai.hpp"
#include "platform/native_ai.hpp"
#include "platform/native_threads.hpp"
#include "compat/native_heap.hpp"
#include <revolution/os.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <type_traits>

static_assert(std::is_same<AIDCallback, starlet::ai::DmaCallback>::value, "Petari's AIDCallback matches Starlet's");

namespace {
using galaxy::platform::AudioBackend;
std::atomic<AudioBackend*> bound{nullptr};
std::mutex binding_mutex;
std::thread::id owner;
std::atomic<uintptr_t> dma_address{0};
starlet::host::AudioPull model_pull = nullptr;
void* model_context = nullptr;
thread_local bool on_pull = false;

[[noreturn]] void contract(const char* message) {
    std::fprintf(stderr, "Native AI contract failure: %s\n", message);
    std::fflush(nullptr);
    std::abort();
}
AudioBackend& backend() {
    auto* b = bound.load(std::memory_order_acquire);
    if (!b) contract("no audio backend bound");
    return *b;
}
// Opening or closing the device waits for its callback, which may wait for the gate.
void control_allowed() {
    if (on_pull || galaxy::platform::thread_in_critical_section())
        contract("audio device control inside a native critical section or the audio callback");
}
void pull(void*, std::int16_t* output, std::size_t frames) noexcept {
    on_pull = true;
    model_pull(model_context, output, frames);
    on_pull = false;
}
}

namespace starlet::ai::platform {
starlet::sdk::BOOL disable_interrupts() { return OSDisableInterrupts(); }
void restore_interrupts(starlet::sdk::BOOL level) { OSRestoreInterrupts(level); }
void raise_interrupt(void (*handler)()) {
    const BOOL enabled = OSDisableInterrupts();
    handler();
    OSRestoreInterrupts(enabled);
}
void* hardware_to_native(starlet::sdk::u32, starlet::sdk::u32) { contract("AI DMA addresses are host pointers"); }
void before_dma_read(const void*, starlet::sdk::u32) {}
void panic(const char* message) { contract(message); }
void with_host_allocation(void (*fn)(void*), void* context) {
    galaxy::compat::HostAllocationScope host;
    galaxy::platform::CancellationDeferral defer;
    fn(context);
}
void open_output(unsigned rate, starlet::host::AudioPull source, void* context) {
    control_allowed();
    galaxy::compat::HostAllocationScope host;
    model_pull = source;
    model_context = context;
    // SdlAudioOutput requires a non-null context; pull reads the model's from model_context.
    backend().configure(rate, pull, &model_context);
}
void close_output() {
    control_allowed();
    galaxy::compat::HostAllocationScope host;
    backend().close();
}
starlet::host::AudioStats output_stats() { return {}; }
// SdlAudioOutput logs a missing device itself.
std::string output_device_error() { return {}; }
}

namespace galaxy::platform {
NativeAiBinding::NativeAiBinding(AudioBackend& value) {
    std::lock_guard<std::mutex> lock(binding_mutex);
    if (bound.load()) contract("AI already bound");
    owner = std::this_thread::get_id();
    bound.store(&value, std::memory_order_release);
}
void stop_native_ai() noexcept {
    if (!bound.load(std::memory_order_acquire)) return;
    if (on_pull || owner != std::this_thread::get_id() || thread_in_critical_section()) std::terminate();
    starlet::ai::shutdown();
    dma_address = 0;
}
NativeAiBinding::~NativeAiBinding() {
    stop_native_ai();
    std::lock_guard<std::mutex> lock(binding_mutex);
    bound.store(nullptr, std::memory_order_release);
}
AiStats native_ai_stats() {
    const auto s = starlet::ai::stats();
    return {starlet::ai::initialized(), s.running, starlet::ai::sample_rate_selector(), s.frames, s.completions, s.waits, s.repeats, s.wait_us};
}
}

extern "C" {
void AIInit(u8* stack) {
    if (stack) contract("AI does not use a console interrupt stack");
    starlet::ai::initialize();
}
void AISetDSPSampleRate(u32 rate) {
    if (rate > 1) contract("invalid AI sample-rate selector");
    starlet::ai::set_sample_rate(rate);
}
AIDCallback AIRegisterDMACallback(AIDCallback callback) { return starlet::ai::register_dma_callback(callback); }
void AIInitDMA(uintptr_t address, u32 bytes) {
    if (!starlet::ai::initialized()) contract("AIInitDMA before AIInit");
    starlet::ai::init_dma(reinterpret_cast<const void*>(address), bytes);
    dma_address = address;
}
void AIStartDMA() { starlet::ai::start_dma(); }
void AIStopDMA() { starlet::ai::stop_dma(); }
uintptr_t AIGetDMAStartAddr() { return dma_address; }
u32 AIGetDMALength() { return starlet::ai::dma_length(); }
}
