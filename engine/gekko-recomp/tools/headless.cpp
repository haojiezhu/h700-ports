// Runs a recompiled game without video or audio output: the GX stream is decoded but
// not drawn. For bring-up and CPU profiling on any host.
//
//   gc-headless DISC [SECONDS]
//
// Input comes from GCRT_INPUT (timed script) or GCRT_NAV (a plan steered by guest-RAM
// state, recorded with GCRT_NAV_RECORD); GCRT_WATCH and GCRT_RAM_DUMP read guest RAM. See
// nav.hpp. On a Wii, pad port 1 is remote 1 as well (GCRT_REMOTE=none: the pad alone), upright
// or held as GCRT_REMOTE=sideways says
// (gcrt::remote_from_pad). GCRT_SLOW_MS adds guest time per field in virtual-time runs; there, a run that
// passes no field for GCRT_STALL (10) s of host time stops with the sampler's report (GCRT_SAMPLE).
// GCRT_PERF=FROM:TO counts the game thread's Cortex-A53 cycles between two guest times: with a plan in virtual
// time every run does the same work, so builds compare exactly.
#include "gcrt/gcrt.hpp"
#include "gcrt/devices.hpp"
#include "gcrt/dsp.hpp"
#ifdef GCRT_TRANSLATED
#include "gcbe/loader.h"
#include "gcbe/modules.hpp"
#endif
#include "gcrt/gx_starlet.hpp"
#include "gcrt/input.hpp"
#include "gcrt/runtime.hpp"
#include "gcrt/sampler.hpp"

#include "nav.hpp"

#include <chrono>
#include <atomic>
#include <thread>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>

#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace gcrt { void heap_monitor(); }

#ifdef __linux__
// The calling thread's hardware counters; as many as a Cortex-A53 counts at once.
class CpuCounters {
public:
    // Called on every retrace with the guest time.
    void retrace(double t) {
        static const char* range = std::getenv("GCRT_PERF");
        if (!range || stage_ == 2) return;
        double from = 0, to = 0;
        if (std::sscanf(range, "%lf:%lf", &from, &to) != 2) { stage_ = 2; return; }
        if (stage_ == 0 && t >= from) {
            stage_ = 1;
            for (std::size_t i = 0; i < kEvents; ++i) {
                perf_event_attr attr{};
                attr.type = PERF_TYPE_RAW;
                attr.size = sizeof attr;
                attr.config = events_[i].code;
                attr.exclude_hv = 1;
                fd_[i] = static_cast<int>(syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0));
            }
            fields_ = 0;
        } else if (stage_ == 1) {
            ++fields_;
            if (t < to) return;
            stage_ = 2;
            std::printf("cpu: %llu fields", static_cast<unsigned long long>(fields_));
            for (std::size_t i = 0; i < kEvents; ++i) {
                std::uint64_t n = 0;
                if (fd_[i] < 0 || read(fd_[i], &n, sizeof n) != sizeof n) n = 0;
                std::printf(", %s %.1fM", events_[i].name, n / 1e6);
            }
            std::printf("\n");
        }
    }

private:
    struct Event { unsigned code; const char* name; };
    static constexpr std::size_t kEvents = 7;
    static constexpr Event events_[kEvents] = {{0x11, "cycles"}, {0x08, "instructions"}, {0x01, "L1I misses"}, {0x17, "L2 misses"},
                                               {0xE1, "waits for instructions"}, {0xE7, "waits for loads"}, {0xE4, "waits for results"}};
    int stage_ = 0, fd_[kEvents] = {};
    std::uint64_t fields_ = 0;
};
#endif

// GCRT_WAV=FILE writes the audio interface output as 16-bit stereo WAV (header at exit).
static std::FILE* wav = nullptr;
static unsigned wav_rate = 32000;
static std::uint64_t wav_frames = 0;

static void finish_wav() {
    if (wav) {
        auto le32 = [](std::uint8_t* p, std::uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; };
        std::uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
        std::uint32_t bytes = static_cast<std::uint32_t>(wav_frames * 4);
        le32(h + 4, 36 + bytes);
        le32(h + 24, wav_rate);
        le32(h + 28, wav_rate * 4);
        h[32] = 4; h[34] = 16;
        std::memcpy(h + 36, "data", 4);
        le32(h + 40, bytes);
        std::fseek(wav, 0, SEEK_SET);
        std::fwrite(h, 1, 44, wav);
        std::fclose(wav);
        std::printf("headless: %llu audio frames at %u Hz\n", (unsigned long long)wav_frames, wav_rate);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s DISC [SECONDS]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (std::getenv("GCRT_VIRTUAL_TIME")) gcrt::virtual_time = true;
    const double seconds = argc > 2 ? std::atof(argv[2]) : 20.0;
    if (const char* v = std::getenv("GCRT_VERBOSE")) gcrt::verbosity = std::atoi(v);
    gcrt::StarletOptions gx;
    gcrt::BootOptions options;
    options.disc = argv[1];
#ifdef GCRT_TRANSLATED
    // Translated code (gcbe): GCBE_BLOB names the image; GCBE_PERFMAP=1 writes a perf map.
    const char* blob = std::getenv("GCBE_BLOB");
    char load_error[256] = "set GCBE_BLOB to a translated code image";
    gcbe_program* translated = blob ? gcbe_load(blob, load_error, sizeof load_error) : nullptr;
    if (!translated) {
        std::fprintf(stderr, "headless: %s\n", load_error);
        return 2;
    }
    if (std::getenv("GCBE_PERFMAP")) gcbe_write_perf_map(translated);
    options.program = {gcbe_functions(translated), gcbe_function_count(translated), gcbe_dol_hash(translated)};
    gcrt::sampler_add_functions(options.program.functions, options.program.count);
    gcbe::enable_module_translation(std::string(blob) + ".modules", translated);
#else
    options.program = gcrt::linked_program();
#endif
    if (const char* saves = std::getenv("GCRT_SAVES")) options.saves = saves;
    options.gx = gcrt::starlet_backend(nullptr, gx);
    if (const char* path = std::getenv("GCRT_WAV")) {
        wav = std::fopen(path, "wb");
        std::uint8_t header[44] = {};
        if (wav) std::fwrite(header, 1, 44, wav);
    }
    options.audio = [](const std::int16_t* samples, std::size_t frames, unsigned rate) {
        if (!wav) return;
        wav_rate = rate;
        wav_frames += frames;
        std::fwrite(samples, 4, frames, wav);
    };
    // GCRT_INPUT=SCRIPT presses buttons on port 1 (see gcrt/input.hpp).
    static gcrt::InputScript script;
    if (const char* text = std::getenv("GCRT_INPUT")) {
        std::string error;
        if (!script.parse(text, error)) {
            std::fprintf(stderr, "headless: %s\n", error.c_str());
            return 2;
        }
    }
    static gcnav::Probe probe;
    if (!probe.init()) return 2;
    // GCRT_NAV=PLAN drives port 1 from the game's state instead (see nav.hpp).
    static gcnav::Controller nav;
    static bool navigating = false;
    if (const char* plan = std::getenv("GCRT_NAV")) {
        std::string error;
        if (!nav.load(plan, error)) {
            std::fprintf(stderr, "headless: %s\n", error.c_str());
            return 2;
        }
        if (const char* rec = std::getenv("GCRT_NAV_RECORD"); rec && !nav.record(rec)) {
            std::fprintf(stderr, "headless: cannot write %s\n", rec);
            return 2;
        }
        nav.on_exit([](int status) {
            gcrt::memory_cards_flush();
            gcrt::dsp_finish();
            finish_wav();
            std::fflush(nullptr);
            std::_Exit(status);
        });
        navigating = true;
    }
    static std::uint64_t boot_ns = gcrt::now_ns();
    options.pads = [](int port) {
        gcrt::PadState p;
        p.connected = port == 0;
        if (port == 0) {
            const double t = (gcrt::now_ns() - boot_ns) / 1e9;
            if (navigating) nav.apply(t, p);
            else script.apply(t, p);
        }
        return p;
    };
    if (const char* hold = std::getenv("GCRT_REMOTE"); hold && !std::strcmp(hold, "none"))
        options.remotes = [](int) { return gcrt::RemoteState{}; };
    static std::uint64_t start = gcrt::now_ns(), last = start;
    static std::clock_t cpu_last = std::clock();
    static std::atomic<std::uint64_t> fields_seen{0};
    options.retrace = [seconds](std::uint32_t xfb, std::uint64_t field) {
        fields_seen.store(field, std::memory_order_relaxed);
        gcrt::heap_monitor();
        probe.retrace((gcrt::now_ns() - boot_ns) / 1e9, field);
#ifdef __linux__
        static CpuCounters counters;
        counters.retrace((gcrt::now_ns() - boot_ns) / 1e9);
#endif
        // GCRT_SLOW_MS=MS (virtual time): each field costs MS more guest time, as on a
        // slower CPU, to see how scripted routes hold up when the game drops frames.
        static const double slow_ms = std::getenv("GCRT_SLOW_MS") ? std::atof(std::getenv("GCRT_SLOW_MS")) : 0;
        if (gcrt::virtual_time && slow_ms > 0) gcrt::advance_virtual_time(gcrt::now_ns() + static_cast<std::uint64_t>(slow_ms * 1e6));
        if (gcrt::virtual_time && gcrt::now_ns() - start >= static_cast<std::uint64_t>(seconds * 1e9)) {
            if (std::getenv("GCRT_SAMPLE")) gcrt::sampler_report(30);
            if (const char* dump = std::getenv("GCRT_SAMPLE_DUMP")) gcrt::sampler_dump(dump);
            gcrt::memory_cards_flush();
            gcrt::dsp_finish();
            finish_wav();
            std::printf("headless: done after %.1f s of guest time\n", seconds);
            std::fflush(nullptr);
            std::_Exit(0);
        }
        std::uint64_t now = gcrt::now_ns();
        if (now - last >= 1000000000ull) {
            const auto& s = gcrt::gx_stats();
            std::clock_t cpu = std::clock();
            int w = 0, h = 0;
            std::size_t stride = 0;
            gcrt::xfb_info(xfb, w, h, stride);
            std::printf("  xfb %dx%d stride %zu, ARAM size %08x\n", w, h, stride, gcrt::read32(0x800000D0));
            std::printf("[%.1fs] fields %llu xfb %08x gx %llu bytes %llu draws %llu copies %llu done, cpu %.0f%%, fibers %llu\n",
                        (now - start) / 1e9, (unsigned long long)field, xfb, (unsigned long long)s.bytes,
                        (unsigned long long)s.draws, (unsigned long long)s.display_copies, (unsigned long long)s.draw_dones,
                        100.0 * double(cpu - cpu_last) / CLOCKS_PER_SEC / ((now - last) / 1e9),
                        (unsigned long long)gcrt::fiber_count());
            last = now;
            cpu_last = cpu;
        }
    };
    if (!gcrt::virtual_time) std::thread([seconds] {
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<long>(seconds * 1000)));
        if (std::getenv("GCRT_SAMPLE")) gcrt::sampler_report(30);
        gcrt::dsp_finish();
            finish_wav();
        gcrt::memory_cards_flush();
        std::printf("headless: done after %.1f s\n", seconds);
        std::fflush(nullptr);
        std::_Exit(0);
    }).detach();
    const int stall = std::getenv("GCRT_STALL") ? std::atoi(std::getenv("GCRT_STALL")) : 10;
    if (gcrt::virtual_time) std::thread([stall] {
        std::uint64_t seen = ~0ull;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(stall));
            const std::uint64_t now = fields_seen.load(std::memory_order_relaxed);
            if (now != seen) {
                seen = now;
                continue;
            }
            std::printf("headless: no field for %d s of host time after field %llu\n", stall, (unsigned long long)now);
            if (std::getenv("GCRT_SAMPLE")) gcrt::sampler_report(30);
            std::fflush(nullptr);
            std::_Exit(2);
        }
    }).detach();
    if (std::getenv("GCRT_SAMPLE")) gcrt::sampler_start(1000);
    if (const char* from = std::getenv("GCRT_SAMPLE_FROM")) {
        double at = std::atof(from);
        std::thread([at] {
            std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<long>(at * 1000)));
            gcrt::sampler_reset();
        }).detach();
    }
    std::string error;
    gcrt::boot(options, error);
    std::fprintf(stderr, "headless: %s\n", error.c_str());
    return 1;
}
