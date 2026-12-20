// Video interface: beam position, display interrupts and the framebuffer registers.
// The beam runs on the host clock: 525 lines per 1/29.97 s (NTSC) or 625 per 1/25 s (PAL);
// each enabled display interrupt fires when the beam reaches its line.
// With a retrace wait site (the return address in the frame where the engine sleeps for the
// retrace; the port's, or GCRT_VI_WAIT=hex) the retrace slips: an interrupt that falls due while
// no guest thread sleeps there is held until one does, at most one field longer than the delay it
// started with. Shorter frames after it make up for the delay; the beam moves on by what exceeds
// kCatchUp. A frame that overruns then costs at most the overrun instead of a whole field.
// GCRT_VI=lock, and virtual time, keep the beam on the host clock.
#include "gcrt/devices.hpp"
#include "gcrt/os_thread.hpp"
#include "gcrt/runtime.hpp"

#include <cstdlib>
#include <cstring>

namespace gcrt {
namespace {

struct VideoInterface final : Device {
    std::uint16_t regs[0x80] = {};
    std::uint64_t epoch = 0;
    EventId next = 0;
    std::uint32_t last_line = 0;
    std::uint64_t fields = 0;
    RetraceHook hook;
    std::uint32_t wait_site = 0;   // nonzero: slip
    bool held = false;
    // seen_waiting: when a due retrace last found the guest at wait_site. Retraces are held
    // only within two frames of it, so a screen that waits elsewhere stays on the clock.
    std::uint64_t held_at = 0, seen_waiting = 0;
    static constexpr std::uint64_t kPollNs = 250000;
    static constexpr std::uint64_t kCatchUp = 14000000;   // below a field, so the next one is still to come
    std::uint64_t behind = 0;   // how late the last retrace was delivered

    const char* name() const override { return "VI"; }
    bool pal() const { return ((regs[1] >> 8) & 3) == 1; }
    std::uint32_t lines() const { return pal() ? 625 : 525; }
    std::uint64_t frame_ns() const { return pal() ? 40000000ull : 33366700ull; }
    std::uint64_t line_ns() const { return frame_ns() / lines(); }

    std::uint32_t current_line(std::uint64_t now) const {
        return static_cast<std::uint32_t>(((now - epoch) % frame_ns()) / line_ns()) + 1;
    }

    std::uint32_t read16(std::uint32_t o) override {
        if (o >= 0x100) return 0;
        switch (o) {
        case 0x2C: note_time_poll(); return current_line(now_ns());
        case 0x2E: {
            note_time_poll();
            std::uint64_t t = (now_ns() - epoch) % line_ns();
            std::uint32_t hlw = regs[3] & 0x1FF;
            return static_cast<std::uint32_t>(t * (hlw ? hlw * 2 : 858) / line_ns()) + 1;
        }
        case 0x6E: return 0;   // no component cable
        default: return regs[o / 2];
        }
    }
    void write16(std::uint32_t o, std::uint32_t v) override {
        if (o >= 0x100) return;
        regs[o / 2] = static_cast<std::uint16_t>(v);
        if (o >= 0x30 && o < 0x40) {
            interrupts_changed();
            arm();
        }
    }
    std::uint32_t irq() override {
        for (int n = 0; n < 4; ++n) {
            std::uint16_t hi = regs[0x18 + n * 2];
            if ((hi & 0x8000) && (hi & 0x1000)) return PI_VI;
        }
        return 0;
    }

    // Time of the next display interrupt line after `now`.
    void arm() {
        if (next) cancel(next);
        next = 0;
        if (held) {
            next = schedule_in(kPollNs, [this] { fire(); });
            return;
        }
        std::uint64_t now = now_ns(), best = ~0ull;
        for (int n = 0; n < 4; ++n) {
            std::uint16_t hi = regs[0x18 + n * 2];
            if (!(hi & 0x1000)) continue;
            std::uint32_t vct = hi & 0x3FF;
            if (!vct || vct > lines()) continue;
            std::uint64_t frame_start = now - (now - epoch) % frame_ns();
            std::uint64_t t = frame_start + (vct - 1) * line_ns();
            if (t <= now) t += frame_ns();
            best = std::min(best, t);
        }
        if (best == ~0ull) best = now + frame_ns() / 2;   // keep the field clock running
        next = schedule_at(best, [this] { fire(); });
    }

    // A guest thread sleeps with wait_site two frames up from its saved stack pointer
    // (OSSleepThread's caller). Runs as a scheduled event, on the guest thread.
    bool engine_waiting() const {
        bool found = false;
        os_thread::each_waiting([&](std::uint32_t t) { found = found || os_thread::return_address(t, 2) == wait_site; });
        return found;
    }

    bool due(std::uint32_t line) const {
        for (int n = 0; n < 4; ++n) {
            std::uint16_t hi = regs[0x18 + n * 2];
            if (!(hi & 0x1000)) continue;
            std::uint32_t vct = hi & 0x3FF;
            if (last_line <= line ? (vct > last_line && vct <= line) : (vct > last_line || vct <= line)) return true;
            if (vct == line) return true;
        }
        return false;
    }

    void fire() {
        next = 0;
        const std::uint64_t now = now_ns();
        if (held) {
            const bool waiting = engine_waiting();
            if (!waiting && now - held_at < frame_ns() / 2 + behind) {
                next = schedule_at(now + kPollNs, [this] { fire(); });
                return;
            }
            held = false;
            behind = waiting ? std::min(now - held_at, kCatchUp) : 0;
            epoch += now - held_at - behind;
            if (waiting) seen_waiting = now;
        } else if (wait_site && due(current_line(now))) {
            if (engine_waiting()) {
                seen_waiting = now;
                behind = 0;
            } else if (now - seen_waiting < 2 * frame_ns()) {
                held = true;
                held_at = now;
                next = schedule_at(now + kPollNs, [this] { fire(); });
                return;
            }
        }
        std::uint32_t line = current_line(now);
        bool any = false;
        for (int n = 0; n < 4; ++n) {
            std::uint16_t& hi = regs[0x18 + n * 2];
            if (!(hi & 0x1000)) continue;
            std::uint32_t vct = hi & 0x3FF;
            // Lines passed since the last check, allowing for the frame wrapping.
            bool passed = last_line <= line ? (vct > last_line && vct <= line) : (vct > last_line || vct <= line);
            if (passed || vct == line) {
                hi |= 0x8000;
                any = true;
            }
        }
        last_line = line;
        if (any) {
            ++fields;
            interrupts_changed();
            if (hook) hook(framebuffer(), fields);
        }
        arm();
    }

    // Physical address of the top field's framebuffer.
    std::uint32_t framebuffer() const {
        std::uint32_t tfbl = (std::uint32_t(regs[0x1C / 2]) << 16) | regs[0x1E / 2];
        std::uint32_t a = tfbl & 0x00FFFFFF;
        if (tfbl & 0x10000000) a <<= 5;
        return a;
    }
};

VideoInterface vi;

} // namespace

void vi_init(RetraceHook hook, std::uint32_t retrace_wait) {
    const char* mode = std::getenv("GCRT_VI");
    const char* site = std::getenv("GCRT_VI_WAIT");
    if (site) retrace_wait = static_cast<std::uint32_t>(std::strtoul(site, nullptr, 16));
    if (retrace_wait && !virtual_time && !(mode && !std::strcmp(mode, "lock"))) {
        vi.wait_site = retrace_wait;
        log("gcrt: VI retrace slips until the guest waits at %08x (GCRT_VI=lock keeps it on the clock)\n", retrace_wait);
    }
    vi.epoch = now_ns();
    vi.hook = std::move(hook);
    register_device(0x2000, 0x1000, &vi);
    vi.arm();
}

std::uint32_t vi_framebuffer() { return vi.framebuffer(); }
std::uint32_t vi_framebuffer_width() { return (vi.regs[0x48 / 2] & 0x3FF) * 16; }
bool vi_enabled() { return vi.regs[1] & 1; }

} // namespace gcrt
