// DSP interface: mailboxes, control/status, ARAM DMA, audio DMA, and the audio interface.
// The DSP itself is not emulated: its boot ROM handshake is reproduced and the uploaded
// microcode is identified by a hash of its IRAM image, then served by Starlet's host model.
// GCRT_DSP_LLE runs Dolphin's DSP interpreter instead (dsp_lle.hpp).
#include "gcrt/devices.hpp"
#include "gcrt/dsp.hpp"
#include "gcrt/gx.hpp"
#include "gcrt/runtime.hpp"
#include "gcrt/sampler.hpp"
#include "starlet/dsp/microcode.hpp"
#include "starlet/dsp/recording.hpp"
#ifdef GCRT_DSP_LLE
#include "dsp_lle.hpp"
#endif

#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <thread>
#include <vector>

namespace gcrt {
namespace {

using starlet::dsp::Microcode;

// GCRT_DSP_RECORD=FILE records what the CPU hands the DSP model (tools/dsp_replay in Starlet).
// The model then runs on the CPU thread, so the record keeps its order.
starlet::dsp::Recorder recorder(kRamSize);
#ifdef GCRT_DSP_LLE
std::unique_ptr<DspLle> lle;
#endif

// Recording, the LLE comparison and virtual time need the model on the CPU thread, so its
// work falls between the CPU events that bound it; GCRT_DSP_INLINE=1 asks for that too.
// Recording and the LLE probe also need every word the microcode reads.
// GCRT_NOMIX=1 renders no voices (diagnostics).
starlet::dsp::Options model_options() {
    starlet::dsp::Options options;
    options.verbosity = verbosity;
    options.render_inline = virtual_time || recorder.active() || std::getenv("GCRT_DSP_INLINE");
#ifdef GCRT_DSP_LLE
    if (lle) options.render_inline = true;
#endif
    options.full_reads = recorder.active() || std::getenv("GCRT_DSP_PROBE");
    options.skip_voices = std::getenv("GCRT_NOMIX") != nullptr;
    return options;
}

enum : std::uint16_t {
    CR_RES = 0x1, CR_PIINT = 0x2, CR_HALT = 0x4, CR_AIDINT = 0x8, CR_AIDINTMSK = 0x10, CR_ARINT = 0x20,
    CR_ARINTMSK = 0x40, CR_DSPINT = 0x80, CR_DSPINTMSK = 0x100, CR_DSPDMA = 0x200, CR_INIT = 0x800,
};

// Clearing the init bit has the DSP run 4 KiB of code loaded from 0x01000000.
constexpr std::uint32_t kInitCodeAddress = 0x01000000;
// The OS's audio init code (__OSInitAudioSystem, 128 bytes) mails 0x80544348 and halts.
constexpr std::uint32_t kOsInitCodeHash = 0x0F13C74C;
constexpr std::uint32_t kOsInitCodeSize = 0x80;

// The thread that delivers mails to the model: the guest's, from its first microcode on.
std::thread::id mail_thread;

// The boot ROM's handshake, then the uploaded microcode's host model. Mails, interrupts and
// DMA go to `out`: the CPU, or with the LLE the comparison.
struct ModelDsp {
    starlet::dsp::Host* out = nullptr;
    bool booted = false, running = false;
    // The DSP runs code the CPU had it load instead of its boot ROM.
    bool loaded_code = false;
    std::vector<std::uint32_t> boot_mails;
    std::unique_ptr<Microcode> ucode;

    // Static destruction may come while the model still renders on its thread, after the
    // event queue it posts interrupts to; the process ends with it.
    ~ModelDsp() { ucode.release(); }

    void reset() {
        running = false;
        loaded_code = false;
        booted = false;
        boot_mails.clear();
        ucode = nullptr;
    }
    void control(std::uint16_t v, bool halted_before, bool halted, bool load) {
        if (v & CR_RES) reset();
        if (load) {
            loaded_code = true;
            running = false;
            booted = false;
        }
        if (halted_before && !halted) start();
        if (!booted && !halted && !running) start();
        if ((v & CR_PIINT) && ucode) ucode->cpu_interrupt();
    }
    // The boot ROM greets the CPU and waits for the task upload parameters.
    void start() {
        if (verbosity > 2) log("DSP: start (running %d)\n", running);
        if (running) return;
        running = true;
        booted = false;
        boot_mails.clear();
        if (loaded_code && phys_ok(kInitCodeAddress, kOsInitCodeSize)) {
            const std::uint32_t hash = starlet::dsp::microcode_hash(phys(kInitCodeAddress), kOsInitCodeSize);
            if (hash == kOsInitCodeHash) {
                out->send_mail(0x80544348, false);
                return;
            }
            log("DSP: init code %08x not modelled; the boot ROM greets instead\n", hash);
        }
        out->send_mail(0x8071FEED, false);
    }
    void receive(std::uint32_t mail) {
        if (!booted) {
            boot_mails.push_back(mail);
            // 0x80F3A001 iram_mmem, 0x80F3C002 iram_addr, 0x80F3A002 iram_length,
            // 0x80F3B002 dram, 0x80F3D001 init vector: ten mails in all.
            if (boot_mails.size() == 10) boot();
            return;
        }
        if (ucode) ucode->mail(mail);
        else if (verbosity > 1) log("DSP: mail %08x to unknown microcode\n", mail);
    }
    void boot() {
        // Boot ROM parameters as (command, value) pairs, in whatever order the game sends them.
        std::uint32_t iram_mmem = 0, iram_length = 0, init_vector = 0;
        for (std::size_t i = 0; i + 1 < boot_mails.size(); i += 2) {
            switch (boot_mails[i]) {
            case 0x80F3A001: iram_mmem = boot_mails[i + 1]; break;
            case 0x80F3A002: iram_length = boot_mails[i + 1]; break;
            case 0x80F3D001: init_vector = boot_mails[i + 1]; break;
            default: break;
            }
        }
        iram_mmem &= 0x3FFFFFFFu;
        booted = true;
        std::uint32_t hash = 0;
        if (phys_ok(iram_mmem, iram_length)) {
            recorder.main_access(iram_mmem, phys(iram_mmem), iram_length);
            hash = starlet::dsp::microcode_hash(phys(iram_mmem), iram_length);
        }
        recorder.microcode(hash, iram_mmem, iram_length, static_cast<std::uint16_t>(init_vector));
        mail_thread = std::this_thread::get_id();
        ucode = starlet::dsp::create_microcode(hash, *out, model_options());
        log("DSP: microcode %08x (%u bytes at %08x, entry %04x): %s\n", hash, iram_length, iram_mmem, init_vector,
            ucode ? ucode->name() : "no model");
        if (ucode) ucode->start();
    }
};

struct DspInterface final : Device {
    std::uint16_t regs[0x40] = {};
    std::uint32_t to_dsp = 0;
    bool to_dsp_pending = false;
    // Queued mails and whether each raises the DSP interrupt. Microcode writes the next
    // mail only once the CPU has read the previous one, so the interrupt belongs to the
    // moment a mail reaches the mailbox.
    std::deque<std::pair<std::uint32_t, bool>> from_dsp;
    bool from_dsp_valid = false;
    std::uint32_t from_dsp_current = 0;
    ModelDsp model;
    // With the LLE: the model runs on the same input for the comparison, or not at all.
    bool model_enabled = true;
    EventId ai_event = 0;
    AudioSink sink;
    std::uint32_t ai_cr = 0, ai_vr = 0, ai_scnt = 0, ai_it = 0;

    const char* name() const override { return "DSP"; }

    std::uint32_t read16(std::uint32_t o) override {
#ifdef GCRT_DSP_LLE
        if (lle) switch (o) {
            case 0x00: return lle->cpu_mailbox() >> 16;
            case 0x02: return lle->cpu_mailbox() & 0xFFFF;
            case 0x04: return lle->read_mail_high();
            case 0x06: return lle->read_mail_low();
            case 0x0A: return (regs[5] & ~kDspLleControlMask) | (lle->read_control() & kDspLleControlMask);
            default: break;
            }
#endif
        switch (o) {
        case 0x00: return ((to_dsp >> 16) & 0x7FFF) | (to_dsp_pending ? 0x8000 : 0);
        case 0x02: return to_dsp & 0xFFFF;
        case 0x04:
            if (verbosity > 3) log("DSP: poll mail valid %d queued %zu\n", from_dsp_valid, from_dsp.size());
            // A DSP thread's mails wait for a safepoint, which the SDK's poll loops may not
            // reach: an empty mailbox lets due events deliver them.
            if (!from_dsp_valid && from_dsp.empty()) run_due_events();
            if (!from_dsp_valid) next_mail();
            return from_dsp_valid ? ((from_dsp_current >> 16) | 0x8000) : (from_dsp_current >> 16) & 0x7FFF;
        case 0x06: {
            std::uint32_t lo = from_dsp_current & 0xFFFF;
            if (from_dsp_valid) {
                from_dsp_valid = false;
                next_mail();
            }
            return lo;
        }
        case 0x0A: return regs[5] & ~CR_RES;
        case 0x16: return regs[0x16 / 2] | 1;   // ARAM mode: initialised
        case 0x3A: return ai_blocks_left();
        default: return o < 0x80 ? regs[o / 2] : 0;
        }
    }
    void write16(std::uint32_t o, std::uint32_t v) override {
        if (o >= 0x80) return;
        if (verbosity > 2 && o != 0x00 && o != 0x02) log("DSP: write %02x = %04x\n", o, v);
        switch (o) {
        case 0x00:
            to_dsp = (to_dsp & 0xFFFF) | (v << 16);
#ifdef GCRT_DSP_LLE
            if (lle) lle->write_mail_high(static_cast<std::uint16_t>(v));
#endif
            return;
        case 0x02:
            to_dsp = (to_dsp & 0xFFFF0000u) | (v & 0xFFFF);
#ifdef GCRT_DSP_LLE
            if (lle) lle->write_mail_low(static_cast<std::uint16_t>(v));
#endif
            receive(to_dsp);
            return;
        case 0x0A: control(static_cast<std::uint16_t>(v)); return;
        case 0x2A:
            regs[o / 2] = static_cast<std::uint16_t>(v);
            aram_dma();
            return;
        case 0x36: {
            bool was = regs[0x36 / 2] & 0x8000;
            regs[o / 2] = static_cast<std::uint16_t>(v);
            if (!was && (v & 0x8000)) start_ai();
            if (!(v & 0x8000)) stop_ai();
            return;
        }
        default: regs[o / 2] = static_cast<std::uint16_t>(v); return;
        }
    }
    std::uint32_t irq() override {
        std::uint16_t cr = regs[5];
        if ((cr & CR_AIDINT) && (cr & CR_AIDINTMSK)) return PI_DSP;
        if ((cr & CR_ARINT) && (cr & CR_ARINTMSK)) return PI_DSP;
        if ((cr & CR_DSPINT) && (cr & CR_DSPINTMSK)) return PI_DSP;
        return 0;
    }

    void control(std::uint16_t v) {
        const bool load = (regs[5] & CR_INIT) && !(v & CR_INIT);
        if (load) recorder.main_access(kInitCodeAddress, phys(kInitCodeAddress), 0x1000);
        recorder.control(v);
#ifdef GCRT_DSP_LLE
        if (lle) lle->write_control(v);
#endif
        std::uint16_t cr = regs[5];
        std::uint16_t clear = v & (CR_AIDINT | CR_ARINT | CR_DSPINT);
        cr = static_cast<std::uint16_t>((cr & (CR_AIDINT | CR_ARINT | CR_DSPINT | CR_DSPDMA)) & ~clear);
        cr |= v & ~(CR_AIDINT | CR_ARINT | CR_DSPINT | CR_DSPDMA | CR_RES);
        bool halted_before = regs[5] & CR_HALT;
        regs[5] = cr;
        if ((v & CR_RES) && model_enabled) {
            from_dsp.clear();
            from_dsp_valid = false;
            to_dsp_pending = false;
        }
        if (model_enabled) model.control(v, halted_before, cr & CR_HALT, load);
        interrupts_changed();
    }

    void send(std::uint32_t mail, bool interrupt) {
        from_dsp.emplace_back(mail, interrupt);
        next_mail();
    }
    void next_mail() {
        if (from_dsp_valid || from_dsp.empty()) return;
        auto [mail, interrupt] = from_dsp.front();
        from_dsp.pop_front();
        from_dsp_current = mail;
        from_dsp_valid = true;
        if (interrupt) {
            regs[5] |= CR_DSPINT;
            interrupts_changed();
        }
    }

    void receive(std::uint32_t mail) {
        // The DSP reads the aux buffers ReverbHiExp writes from the next frame on.
        reverb_join();
        recorder.mail_in(mail);
        to_dsp_pending = false;
        if (model_enabled) model.receive(mail);
    }

    void aram_dma() {
        std::uint32_t mm = ((std::uint32_t(regs[0x20 / 2]) << 16) | regs[0x22 / 2]) & 0x03FFFFE0u;
        std::uint32_t ar = ((std::uint32_t(regs[0x24 / 2]) << 16) | regs[0x26 / 2]) & 0x03FFFFE0u;
        std::uint32_t cnt = (std::uint32_t(regs[0x28 / 2]) << 16) | regs[0x2A / 2];
        bool to_main = cnt & 0x80000000u;
        std::uint32_t length = cnt & 0x03FFFFE0u;
        if (!phys_ok(mm, length)) fatal("ARAM DMA outside RAM: %08x+%x", mm, length);
        if (to_main) {
            watch_dma("ARAM to main", mm, length);
            gx_flush();
        }
        gx_before_dma(mm, length, to_main);
        if (verbosity > 3) log("ARAM DMA %s main %08x aram %08x len %x mode %04x\n", to_main ? "->main" : "->aram", mm, ar, length, regs[0x12 / 2]);
        if (to_main && mm < 0x3100) log("ARAM DMA into low memory: %08x+%x from %08x\n", mm, length, ar);
        // 16 MiB of internal ARAM and no expansion. The size register's mode (2 MiB << mode)
        // sets how the controller decodes addresses for the internal chip; past that is the
        // expansion bus, where writes are lost and reads return zero. In the 32 MiB mode a
        // 16 MiB chip ignores address bit 22: the older SDK's size probe looks for exactly
        // that alias; the newer one only tests for expansion memory above 16 MiB.
        std::uint32_t mode = regs[0x12 / 2] & 7;
        std::uint32_t decoded = 0x200000u << std::min<std::uint32_t>(mode, 4);
        std::uint8_t* a = aram();
        std::uint32_t run = 0, run_length = 0;
        for (std::uint32_t done = 0; done < length; ++done) {
            std::uint32_t at = ar + done;
            bool present = at < std::max(decoded, 0x200000u);
            if (mode >= 4) at = (at & 0x3FFFFFu) | ((at >> 1) & 0xC00000u);
            else present = present && at < kAramSize;
            at &= kAramSize - 1;
            if (to_main) phys(mm)[done] = present ? a[at] : 0;
            else if (present) {
                a[at] = phys(mm)[done];
                if (run_length && run + run_length != at) {
                    recorder.aram_write(run, a + run, run_length);
                    run_length = 0;
                }
                if (!run_length) run = at;
                ++run_length;
            }
        }
        if (run_length) recorder.aram_write(run, a + run, run_length);
        regs[0x2A / 2] = 0;
        regs[0x28 / 2] &= 0x8000;
        regs[5] |= CR_ARINT;
        interrupts_changed();
    }

        // ---- Audio DMA ----
    std::uint64_t ai_started = 0, ai_period = 0, ai_due = 0;
    unsigned rate() const { return (ai_cr & 0x40) ? 32000 : 48000; }
    std::uint32_t ai_blocks() const { return regs[0x36 / 2] & 0x7FFF; }
    std::uint32_t ai_blocks_left() const {
        if (!(regs[0x36 / 2] & 0x8000) || !ai_period) return 0;
        std::uint64_t elapsed = now_ns() - ai_started;
        std::uint64_t left = elapsed >= ai_period ? 0 : (ai_period - elapsed) * ai_blocks() / ai_period;
        return static_cast<std::uint32_t>(left);
    }
    void start_ai() {
        stop_ai();
        ai_due = now_ns();
        play_block();
    }
    void stop_ai() {
        if (ai_event) cancel(ai_event);
        ai_event = 0;
        ai_period = 0;
    }
    void play_block() {
        std::uint32_t address = ((std::uint32_t(regs[0x30 / 2]) << 16) | regs[0x32 / 2]) & 0x03FFFFE0u;
        std::uint32_t bytes = ai_blocks() * 32;
        if (verbosity > 2) log("AI DMA %08x+%x at %u Hz t=%.3f\n", address, bytes, rate(), now_ns() / 1e9);
        std::uint32_t frames = bytes / 4;
        if (!frames) return;
        if (sink && phys_ok(address, bytes)) {
            gx_before_dma(address, bytes, false);
            std::vector<std::int16_t> samples(frames * 2);
            const std::uint8_t* p = phys(address);
            for (std::uint32_t i = 0; i < frames * 2; ++i)
                samples[i] = static_cast<std::int16_t>((p[i * 2] << 8) | p[i * 2 + 1]);
            sink(samples.data(), frames, rate());
        }
        // Blocks follow each other at the sample rate: a late event shortens the next block's
        // wait instead of delaying every later block. A block or more behind restarts the clock.
        const std::uint64_t now = now_ns();
        if (ai_due + ai_period <= now) ai_due = now;
        ai_started = ai_due;
        ai_period = std::uint64_t(frames) * 1000000000ull / rate();
        ai_due += ai_period;
        ai_event = schedule_at(ai_due, [this] {
            ai_event = 0;
            regs[5] |= CR_AIDINT;
            interrupts_changed();
            if (regs[0x36 / 2] & 0x8000) play_block();
        });
    }
};

DspInterface dsp;

struct Api final : starlet::dsp::Host {
    void send_mail(std::uint32_t mail, bool interrupt) override {
        if (std::this_thread::get_id() != mail_thread && mail_thread != std::thread::id()) {
            // A render thread's mail (later JASystem, Wii AX): the mailbox is the guest's.
            schedule_at(now_ns(), [this, mail, interrupt] { send_mail(mail, interrupt); });
            wake_guest();
            return;
        }
        recorder.mail_out(mail, interrupt);
        dsp.send(mail, interrupt);
    }
    void raise_interrupt() override {
        recorder.interrupt();
        dsp.regs[5] |= CR_DSPINT;
        interrupts_changed();
    }
    void post_interrupt() override {
        schedule_at(now_ns(), [this] { raise_interrupt(); });
        wake_guest();
    }
    std::uint8_t* main_memory(std::uint32_t address, std::uint32_t size) override {
        if (!phys_ok(address, size)) return nullptr;
        recorder.main_access(address, phys(address), size);
        return phys(address);
    }
    const std::uint8_t* aram() override { return gcrt::aram(); }
    void log(const char* line) override { gcrt::log("%s\n", line); }
};
Api api;

#ifdef GCRT_DSP_LLE
// The model beside the LLE: it reads main memory as the LLE left it, and its outputs go to
// the comparison only.
struct CompareApi final : starlet::dsp::Host {
    void send_mail(std::uint32_t mail, bool interrupt) override { lle->model_mail(mail, interrupt); }
    void raise_interrupt() override { lle->model_interrupt(); }
    void post_interrupt() override {
        schedule_at(now_ns(), [this] { raise_interrupt(); });
        wake_guest();
    }
    std::uint8_t* main_memory(std::uint32_t address, std::uint32_t size) override {
        return phys_ok(address, size) ? phys(address) : nullptr;
    }
    bool dma_from_dsp(std::uint32_t address, const std::uint16_t* words, std::uint32_t count) override {
        if (!phys_ok(address, count * 2)) return false;
        lle->model_dma(address, words, count);
        return true;
    }
    const std::uint8_t* aram() override { return gcrt::aram(); }
    void checkpoint(std::uint16_t* dram) override { lle->model_checkpoint(dram); }
    void log(const char* line) override { gcrt::log("%s\n", line); }
};
CompareApi compare_api;
#endif

// Audio interface registers (0xCC006C00). The streaming sample counter runs at the
// streaming rate (AFR: 48 or 32 kHz) while PSTAT is set.
struct AudioInterface final : Device {
    std::uint32_t scnt_base = 0;
    std::uint64_t scnt_since = 0;
    const char* name() const override { return "AI"; }
    unsigned stream_rate() const { return (dsp.ai_cr & 0x2) ? 48000 : 32000; }
    std::uint32_t counter() const {
        if (!(dsp.ai_cr & 0x1)) return scnt_base;
        return scnt_base + static_cast<std::uint32_t>((now_ns() - scnt_since) * stream_rate() / 1000000000ull);
    }
    std::uint32_t read32(std::uint32_t o) override {
        switch (o) {
        case 0x00: return dsp.ai_cr;
        case 0x04: return dsp.ai_vr;
        case 0x08: note_time_poll(); return counter();
        case 0x0C: return dsp.ai_it;
        default: return 0;
        }
    }
    std::uint32_t read16(std::uint32_t o) override {
        std::uint32_t w = read32(o & ~3u);
        return (o & 2) ? (w & 0xFFFF) : (w >> 16);
    }
    void write32(std::uint32_t o, std::uint32_t v) override {
        switch (o) {
        case 0x00: {
            std::uint32_t current = counter();
            bool was_playing = dsp.ai_cr & 0x1;
            std::uint32_t status = (dsp.ai_cr & 0x8) & ~(v & 0x8);   // AIINT: write one to clear
            dsp.ai_cr = status | (v & ~0x28u);                         // SCRESET is a strobe
            scnt_base = (v & 0x20) ? 0 : current;
            if ((v & 0x1) && (!was_playing || (v & 0x20))) scnt_since = now_ns();
            else if (v & 0x1) scnt_since = now_ns();
            interrupts_changed();
            break;
        }
        case 0x04: dsp.ai_vr = v; break;
        case 0x08: break;
        case 0x0C: dsp.ai_it = v; break;
        default: break;
        }
    }
    std::uint32_t irq() override { return ((dsp.ai_cr & 0x8) && (dsp.ai_cr & 0x4)) ? PI_AI : 0; }
};
AudioInterface ai;

} // namespace

bool dsp_renders_inline() { return model_options().render_inline; }

void dsp_finish() {
#ifdef GCRT_DSP_LLE
    if (lle) lle->finish();
#endif
    recorder.close();
}

void dsp_init(AudioSink sink) {
    dsp.sink = std::move(sink);
    dsp.model.out = &api;
    if (const char* path = std::getenv("GCRT_DSP_RECORD")) {
        if (!recorder.open(path)) fatal("GCRT_DSP_RECORD: cannot write %s", path);
        std::atexit([] { recorder.close(); });
    }
    if (const char* rom = std::getenv("GCRT_DSP_LLE")) {
#ifdef GCRT_DSP_LLE
        if (recorder.active()) fatal("GCRT_DSP_LLE and GCRT_DSP_RECORD exclude each other");
        lle = create_dsp_lle(rom, std::getenv("GCRT_DSP_COMPARE"), [] {
            dsp.regs[5] |= CR_DSPINT;
            interrupts_changed();
        });
        if (!lle) fatal("GCRT_DSP_LLE: no dsp_rom.bin and dsp_coef.bin in %s", rom);
        dsp.model_enabled = lle->comparing();
        dsp.model.out = &compare_api;
        log("DSP: Dolphin's DSP LLE%s\n", dsp.model_enabled ? ", model compared" : "");
#else
        (void)rom;
        fatal("GCRT_DSP_LLE: built without GC_DSP_LLE");
#endif
    }
    // As Dolphin's DSP starts.
    dsp.regs[5] = CR_INIT | CR_HALT;
    register_device(0x5000, 0x200, &dsp);
    register_device(0x6C00, 0x20, &ai);
}

} // namespace gcrt
