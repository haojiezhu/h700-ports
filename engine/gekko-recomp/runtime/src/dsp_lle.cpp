// Dolphin's DSP interpreter (GPL-2.0-or-later, built from Starlet's tools/dsp_replay) as the
// audio DSP, and the comparison of a host model against it. See dsp_lle.hpp.
#include "dsp_lle.hpp"

#include "gcrt/runtime.hpp"
#include "starlet/dsp/microcode.hpp"

#include "Common/CommonTypes.h"
#include "Core/DSP/DSPCaptureLogger.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace DSPReplay {
u64 time_base = 0;
}

namespace gcrt {
namespace {

constexpr std::uint64_t kDspHz = 81000000;   // CPU clock / 6
constexpr std::uint64_t kSliceNs = 250000;

// The model's and the LLE's outputs for the same CPU input: mails in order, interrupts per
// render command, and every word each DMAs to main memory, paired by address in order.
// The CPU's mails are split into commands as Luigi's Mansion's microcode reads them.
class Comparison {
public:
    explicit Comparison(std::FILE* out) : out_(out) {}

    void cpu_mail(u32 mail) {
        std::lock_guard<std::mutex> lock(mu_);
        if (expected_) {
            words_.push_back(mail);
            if (--expected_) return;
            command();
            return;
        }
        // Inside a frame command every mail starts the next sub-frame.
        if (syncs_left_) {
            --syncs_left_;
            ++frame(current_).syncs;
            return;
        }
        words_.assign(1, mail);
        switch ((mail >> 24) & 0x7F) {
        case 0x01: expected_ = 4; break;
        case 0x02: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0C: expected_ = 2; break;
        case 0x0A: case 0x0B: expected_ = 1; break;
        default: expected_ = 0; break;
        }
        if (!expected_) command();
    }
    void lle_mail(u32 mail) { mail_from(0, mail); }
    void model_mail(u32 mail) { mail_from(1, mail); }
    void lle_interrupt() { interrupt_from(0); }
    void model_interrupt() { interrupt_from(1); }
    void lle_dma(u32 address, const u16* words, u32 count) { dma_from(0, address, words, count); }
    void model_dma(u32 address, const u16* words, u32 count) { dma_from(1, address, words, count); }

    // Data memory at a probe point. Luigi's Mansion's microcode keeps the voice index and
    // type at 0x354 and 0x480, and command operands and loop state the model does not keep
    // at 0x340-0x38F and 0x3A0-0x3A2.
    void probe(u16 pc, const u16* lle, const u16* model) {
        std::lock_guard<std::mutex> lock(mu_);
        Probe& p = probes_[pc];
        ++p.points;
        u32 count = 0;
        char ranges[512];
        int used = 0, listed = 0;
        const auto same = [&](u32 a) { return lle[a] == model[a] || (a >= 0x340 && a < 0x390) || (a >= 0x3A0 && a < 0x3A3); };
        for (u32 a = 0; a < 0x1000;) {
            if (same(a)) {
                ++a;
                continue;
            }
            u32 b = a;
            while (b < 0x1000 && !same(b)) ++b;
            count += b - a;
            if (listed++ < 8 && used < 400)
                used += std::snprintf(ranges + used, sizeof ranges - used, " %03x-%03x(%04x/%04x)", a, b - 1, lle[a],
                                      model[a]);
            a = b;
        }
        if (!count) return;
        ++p.differ;
        const u16 type = lle[0x480];
        if (pc_is_voice(pc)) ++p.types[type];
        if (printed_++ < probe_lines_)
            std::fprintf(out_, "probe frame %llu pc %04x voice %u type %02x: %u words differ (LLE/model):%s\n",
                         (unsigned long long)current_, pc, lle[0x354], type, count, ranges);
    }
    void set_voice_probe(u16 pc) { voice_pc_ = pc; }

    // From the exit path, which may be another thread.
    void finish() {
        std::lock_guard<std::mutex> lock(mu_);
        if (finished_) return;
        finished_ = true;
        flush(~0ull);
        for (const auto& [pc, p] : probes_) {
            std::fprintf(out_, "probe pc %04x: %llu points, %llu differ", pc, (unsigned long long)p.points,
                         (unsigned long long)p.differ);
            for (const auto& [type, n] : p.types) std::fprintf(out_, "; type %02x %llu", type, (unsigned long long)n);
            std::fprintf(out_, "\n");
        }
        std::fprintf(out_,
                     "summary: %llu render commands, mails %llu compared %llu differ %llu only-LLE %llu only-model; "
                     "interrupts LLE %llu model %llu; output %llu words %llu differ (max %d); voice %llu words %llu "
                     "differ; other %llu words %llu differ; DMA only-LLE %llu only-model %llu words\n",
                     (unsigned long long)renders_, (unsigned long long)total_.mails,
                     (unsigned long long)total_.mail_diff, (unsigned long long)total_.mail_only[0],
                     (unsigned long long)total_.mail_only[1], (unsigned long long)total_.irqs[0],
                     (unsigned long long)total_.irqs[1], (unsigned long long)total_.out, (unsigned long long)total_.out_diff,
                     total_.out_max, (unsigned long long)total_.voice, (unsigned long long)total_.voice_diff,
                     (unsigned long long)total_.other, (unsigned long long)total_.other_diff,
                     (unsigned long long)total_.only[0], (unsigned long long)total_.only[1]);
        std::fflush(out_);
    }

private:
    struct Frame {
        u32 header = 0, left = 0, right = 0, subframes = 0;
        u64 syncs = 0, irqs[2] = {}, mails = 0, mail_diff = 0, mail_only[2] = {};
        u64 out = 0, out_diff = 0, voice = 0, voice_diff = 0, other = 0, other_diff = 0, only[2] = {};
        int out_max = 0;
        std::string notes;
        int noted = 0;
        void note(const char* format, ...) __attribute__((format(printf, 2, 3))) {
            if (++noted > 8) return;
            char text[160];
            va_list args;
            va_start(args, format);
            std::vsnprintf(text, sizeof text, format, args);
            va_end(args);
            notes += "\n    ";
            notes += text;
        }
    };
    struct Word {
        u16 value;
        u64 frame;
    };

    Frame& frame(u64 index) { return frames_[index]; }

    void command() {
        const u32 header = words_[0];
        switch ((header >> 24) & 0x7F) {
        case 0x01:
            voice_table_ = words_[1] & 0x01FFFFFF;
            voice_end_ = voice_table_ + (header & 0xFFFF) * 0x180;
            break;
        case 0x02: {
            ++renders_;
            const u64 next = current_ + 1;
            flush(next >= 2 ? next - 2 : 0);
            current_ = next;
            Frame& f = frame(current_);
            f.header = header;
            f.subframes = (header >> 16) & 0xFF;
            f.left = words_[1] & 0x01FFFFFF;
            f.right = words_[2] & 0x01FFFFFF;
            syncs_left_ = f.subframes;
            break;
        }
        default: break;
        }
        words_.clear();
    }

    void interrupt_from(int side) {
        std::lock_guard<std::mutex> lock(mu_);
        ++frame(current_).irqs[side];
    }

    void mail_from(int side, u32 mail) {
        std::lock_guard<std::mutex> lock(mu_);
        if (verbosity > 1) log("DSP compare: %s mail %08x\n", side ? "model" : "LLE", mail);
        // Pairing starts with the microcode's first mail, after the boot ROM's greeting.
        if (greeted_[side] < 2) {
            if (mail == 0x8071FEED) greeted_[side] = 1;
            if (greeted_[side] == 0 || mail == 0x8071FEED) return;
            greeted_[side] = 2;
        }
        auto& mine = mails_[side];
        auto& other = mails_[side ^ 1];
        if (other.empty()) {
            mine.push_back({mail, current_});
            return;
        }
        const auto [theirs, at] = other.front();
        other.pop_front();
        Frame& f = frame(at);
        ++f.mails;
        const u32 lle = side ? theirs : mail, model = side ? mail : theirs;
        if (lle != model) {
            ++f.mail_diff;
            f.note("mail LLE %08x model %08x", lle, model);
        } else if (f.noted < 8 && verbosity > 1) {
            f.note("mail %08x", lle);
        }
    }

    void dma_from(int side, u32 address, const u16* words, u32 count) {
        std::lock_guard<std::mutex> lock(mu_);
        address &= 0x01FFFFFF;
        for (u32 i = 0; i < count; ++i) {
            const u32 key = (address >> 1) + i;
            auto& other = pending_[side ^ 1];
            auto it = other.find(key);
            if (it == other.end() || it->second.empty()) {
                pending_[side][key].push_back({words[i], current_});
                continue;
            }
            const Word theirs = it->second.front();
            it->second.pop_front();
            if (it->second.empty()) other.erase(it);
            const u16 lle = side ? theirs.value : words[i], model = side ? words[i] : theirs.value;
            compare(frame(theirs.frame), key << 1, lle, model);
        }
    }

    bool output(const Frame& f, u32 address) const {
        const u32 size = f.subframes * 0xA0;
        return (address >= f.left && address < f.left + size) || (address >= f.right && address < f.right + size);
    }

    void compare(Frame& f, u32 address, u16 lle, u16 model) {
        if (output(f, address)) {
            ++f.out;
            if (lle != model) {
                ++f.out_diff;
                const int d = std::abs(int(s16(lle)) - int(s16(model)));
                if (d > f.out_max) f.out_max = d;
                if (f.out_diff == 1) f.note("output %08x LLE %04x model %04x", address, lle, model);
            }
        } else if (address >= voice_table_ && address < voice_end_) {
            ++f.voice;
            if (lle != model) {
                ++f.voice_diff;
                if (f.voice_diff <= 3)
                    f.note("voice %u word %02x LLE %04x model %04x", (address - voice_table_) / 0x180,
                           (address - voice_table_) % 0x180 / 2, lle, model);
            }
        } else {
            ++f.other;
            if (lle != model) {
                ++f.other_diff;
                if (f.other_diff <= 3) f.note("%08x LLE %04x model %04x", address, lle, model);
            }
        }
    }

    // Drops what is still unpaired from frames up to `last`, then reports them.
    void flush(u64 last) {
        for (int side = 0; side < 2; ++side) {
            for (auto it = pending_[side].begin(); it != pending_[side].end();) {
                auto& q = it->second;
                while (!q.empty() && q.front().frame <= last) {
                    Frame& f = frame(q.front().frame);
                    if (f.only[side]++ < 1)
                        f.note("%s only: %08x = %04x", side ? "model" : "LLE", it->first << 1, q.front().value);
                    q.pop_front();
                }
                it = q.empty() ? pending_[side].erase(it) : std::next(it);
            }
            auto& m = mails_[side];
            while (!m.empty() && m.front().second <= last) {
                Frame& f = frame(m.front().second);
                ++f.mail_only[side];
                f.note("mail %08x from %s only", m.front().first, side ? "model" : "LLE");
                m.pop_front();
            }
        }
        while (!frames_.empty() && frames_.begin()->first <= last) {
            report(frames_.begin()->first, frames_.begin()->second);
            frames_.erase(frames_.begin());
        }
    }

    void report(u64 index, const Frame& f) {
        total_.mails += f.mails;
        total_.mail_diff += f.mail_diff;
        for (int s = 0; s < 2; ++s) {
            total_.irqs[s] += f.irqs[s];
            total_.mail_only[s] += f.mail_only[s];
            total_.only[s] += f.only[s];
        }
        total_.out += f.out;
        total_.out_diff += f.out_diff;
        total_.out_max = std::max(total_.out_max, f.out_max);
        total_.voice += f.voice;
        total_.voice_diff += f.voice_diff;
        total_.other += f.other;
        total_.other_diff += f.other_diff;
        const bool same = !f.mail_diff && !f.mail_only[0] && !f.mail_only[1] && f.irqs[0] == f.irqs[1] && !f.out_diff &&
                          !f.voice_diff && !f.other_diff && !f.only[0] && !f.only[1];
        std::fprintf(out_,
                     "frame %llu %08x syncs %llu: %s mails %llu/%llu differ, only %llu/%llu; irq %llu/%llu; out %llu/%llu "
                     "max %d; voice %llu/%llu; other %llu/%llu; only LLE %llu model %llu%s\n",
                     (unsigned long long)index, f.header, (unsigned long long)f.syncs, same ? "SAME" : "DIFF",
                     (unsigned long long)f.mail_diff, (unsigned long long)f.mails, (unsigned long long)f.mail_only[0],
                     (unsigned long long)f.mail_only[1], (unsigned long long)f.irqs[0], (unsigned long long)f.irqs[1],
                     (unsigned long long)f.out_diff, (unsigned long long)f.out, f.out_max,
                     (unsigned long long)f.voice_diff, (unsigned long long)f.voice, (unsigned long long)f.other_diff,
                     (unsigned long long)f.other, (unsigned long long)f.only[0], (unsigned long long)f.only[1],
                     f.notes.c_str());
    }

    std::mutex mu_;
    bool finished_ = false;
    std::FILE* out_;
    std::vector<u32> words_;
    u32 expected_ = 0;
    u32 voice_table_ = 0, voice_end_ = 0;
    u64 current_ = 0, renders_ = 0;
    u32 syncs_left_ = 0;
    struct Probe {
        u64 points = 0, differ = 0;
        std::map<u16, u64> types;
    };
    std::map<u16, Probe> probes_;
    u16 voice_pc_ = 0xFFFF;
    bool pc_is_voice(u16 pc) const { return pc == voice_pc_; }
    u64 printed_ = 0;
    const u64 probe_lines_ = std::getenv("GCRT_DSP_PROBE_LINES") ? std::strtoull(std::getenv("GCRT_DSP_PROBE_LINES"), nullptr, 0) : 500;
    int greeted_[2] = {};
    std::map<u64, Frame> frames_;
    std::deque<std::pair<u32, u64>> mails_[2];
    std::unordered_map<u32, std::deque<Word>> pending_[2];
    Frame total_;
};

class Lle;
Lle* active = nullptr;

class Lle final : public DspLle, DSP::DSPCaptureLogger {
public:
    Lle(std::function<void()> interrupt, std::FILE* compare)
        : interrupt_(std::move(interrupt)), compare_(compare ? new Comparison(compare) : nullptr) {}

    bool init(const char* rom_dir) {
        DSP::DSPInitOptions opts;
        const std::string dir = rom_dir;
        if (!load_rom(dir + "/dsp_rom.bin", opts.irom_contents.data(), DSP::DSP_IROM_BYTE_SIZE) ||
            !load_rom(dir + "/dsp_coef.bin", opts.coef_contents.data(), DSP::DSP_COEF_BYTE_SIZE))
            return false;
        opts.core_type = DSP::DSPInitOptions::CoreType::Interpreter;
        delete opts.capture_logger;
        opts.capture_logger = this;
        DSP::InitInstructionTable();
        if (!core_.Initialize(opts)) return false;
        origin_ = now_ns();
        if (const char* v = std::getenv("GCRT_DSP_PROBE_VOICE"); v && compare_)
            compare_->set_voice_probe(u16(std::strtoul(v, nullptr, 16)));
        schedule_slice();
        return true;
    }

    void advance() override {
        const u64 target = (now_ns() - origin_) * kDspHz / 1000000000ull;
        if (target <= cycles_) return;
        if (probing_) {
            // One instruction per cycle, holding at a probe point the model has not reached.
            while (!hold_ && cycles_ < target) {
                step();
                if (probe_[core_.DSPState().pc] && ++lle_points_ > model_points_) hold_ = true;
            }
            DSPReplay::time_base = cycles_;
            return;
        }
        u64 owed = target - cycles_;
        cycles_ = target;
        DSPReplay::time_base = target;
        // The interpreter returns early from idle loops, as in Dolphin: the rest is idle.
        if (!watch_.empty()) {
            cycles_ -= owed;
            while (owed--) step();
            return;
        }
        while (owed) {
            const int run = static_cast<int>(std::min<u64>(owed, 1u << 20));
            owed -= run;
            core_.RunCycles(run);
        }
    }
    void write_mail_high(u16 v) override {
        advance();
        mail_high_ = v;
        core_.WriteMailboxHigh(DSP::Mailbox::CPU, v);
    }
    void write_mail_low(u16 v) override {
        advance();
        if (trace_) log("DSP LLE %.6f: CPU mail %08x\n", now_ns() / 1e9, (u32(mail_high_) << 16) | v);
        core_.WriteMailboxLow(DSP::Mailbox::CPU, v);
        if (compare_) compare_->cpu_mail((u32(mail_high_) << 16) | v);
    }
    u32 cpu_mailbox() override {
        advance();
        return core_.PeekMailbox(DSP::Mailbox::CPU);
    }
    u16 read_mail_high() override {
        advance();
        return core_.ReadMailboxHigh(DSP::Mailbox::DSP);
    }
    u16 read_mail_low() override {
        advance();
        return core_.ReadMailboxLow(DSP::Mailbox::DSP);
    }
    u16 write_control(u16 v) override {
        advance();
        auto& interp = core_.GetInterpreter();
        interp.WriteControlRegister(v);
        if (v & DSP::CR_EXTERNAL_INT) {
            core_.CheckExternalInterrupt();
            core_.CheckExceptions();
        }
        return interp.ReadControlRegister();
    }
    u16 read_control() override {
        advance();
        return core_.GetInterpreter().ReadControlRegister();
    }

    bool comparing() const override { return compare_ != nullptr; }
    void model_mail(u32 mail, bool interrupt) override {
        compare_->model_mail(mail);
        if (interrupt) compare_->model_interrupt();
    }
    void model_interrupt() override { compare_->model_interrupt(); }
    void model_dma(u32 address, const u16* words, u32 count) override { compare_->model_dma(address, words, count); }
    // The LLE runs ahead of guest time to the model's probe point if needed; then the model
    // continues from the LLE's data memory, so each difference shows where it starts.
    void model_checkpoint(u16* dram) override {
        if (!probing_) return;
        ++model_points_;
        for (u64 n = 0; !hold_ && n < 100000000; ++n) {
            step();
            if (probe_[core_.DSPState().pc] && ++lle_points_ == model_points_) hold_ = true;
        }
        if (!hold_ || lle_points_ != model_points_) {
            log("DSP LLE: probe %llu not reached (LLE at %llu, pc %04x); probing stops\n",
                (unsigned long long)model_points_, (unsigned long long)lle_points_, core_.DSPState().pc);
            probing_ = hold_ = false;
            return;
        }
        const u16* lle = core_.DSPState().dram;
        compare_->probe(core_.DSPState().pc, lle, dram);
        std::memcpy(dram, lle, 0x1000 * sizeof(u16));
        hold_ = false;
    }
    void finish() override {
        if (compare_) compare_->finish();
    }

    // Host callbacks.
    void interrupt() {
        if (trace_) log("DSP LLE %.6f: interrupt (pc %04x)\n", now_ns() / 1e9, core_.DSPState().pc);
        if (compare_) compare_->lle_interrupt();
        interrupt_();
    }
    void dma_out(u32 address, const u16* words, u32 count) {
        if (trace_ > 1) log("DSP LLE %.6f: DMA %04x words to %08x\n", now_ns() / 1e9, count, address);
        if (compare_) compare_->lle_dma(address, words, count);
    }
    void code_loaded(const u8* code, size_t size) {
        const u32 hash = starlet::dsp::microcode_hash(code, u32(size));
        log("DSP LLE: microcode loaded, %zu bytes, hash %08x\n", size, hash);
        if (const char* dir = std::getenv("GCRT_DSP_LLE_DUMP")) {
            char path[1024];
            std::snprintf(path, sizeof path, "%s/ucode-%08x.bin", dir, hash);
            if (std::FILE* f = std::fopen(path, "wb")) {
                std::fwrite(code, 1, size, f);
                std::fclose(f);
            }
        }
    }

private:
    static bool load_rom(const std::string& path, u16* out, size_t bytes) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::vector<u8> b(bytes);
        const bool ok = std::fread(b.data(), 1, bytes, f) == bytes;
        std::fclose(f);
        for (size_t i = 0; ok && i < bytes / 2; ++i) out[i] = u16((b[i * 2] << 8) | b[i * 2 + 1]);
        return ok;
    }
    void schedule_slice() {
        schedule_in(kSliceNs, [this] {
            advance();
            schedule_slice();
        });
    }

    // DSPCaptureLogger: the DSP's mails to the CPU, as the low half completes them.
    void step() {
        core_.GetInterpreter().RunCyclesThread(1);
        ++cycles_;
        const u16 pc = core_.DSPState().pc;
        if (!watch_.empty() && watch_.count(pc) && pc != last_watch_) log("DSP LLE %.6f: pc %04x\n", now_ns() / 1e9, pc);
        last_watch_ = pc;
    }

    void LogIFXRead(u16, u16) override {}
    void LogIFXWrite(u16 address, u16 value) override {
        if ((address & 0xFF) != DSP::DSP_DMBL) return;
        const u32 mail = (core_.PeekMailbox(DSP::Mailbox::DSP) & 0x7FFF0000u) | value | 0x80000000u;
        if (trace_) log("DSP LLE %.6f: DSP mail %08x (pc %04x)\n", now_ns() / 1e9, mail, core_.DSPState().pc);
        if (compare_) compare_->lle_mail(mail);
    }
    void LogDMA(u16, u32, u16, u16, const u8*) override {}

    std::function<void()> interrupt_;
    std::unique_ptr<Comparison> compare_;
    DSP::DSPCore core_;
    u64 origin_ = 0, cycles_ = 0;
    u16 mail_high_ = 0;
    // GCRT_DSP_LLE_TRACE=1 logs mails and interrupts, 2 also DMA to main memory.
    // GCRT_DSP_PROBE=PC,... (hex): lockstep data memory comparison at these microcode
    // addresses, matched in order with the model's checkpoints; GCRT_DSP_PROBE_VOICE=PC
    // names the per-voice one.
    std::vector<bool> probe_ = parse_probe();
    bool probing_ = compare_ && std::getenv("GCRT_DSP_PROBE"), hold_ = false;
    u64 lle_points_ = 0, model_points_ = 0;
    static std::vector<bool> parse_probe() {
        std::vector<bool> out(0x10000);
        const char* w = std::getenv("GCRT_DSP_PROBE");
        for (char* end; w && *w; w = *end ? end + 1 : end) out[std::strtoul(w, &end, 16) & 0xFFFF] = true;
        return out;
    }
    std::set<u16> watch_ = parse_watch();
    u16 last_watch_ = 0xFFFF;
    static std::set<u16> parse_watch() {
        std::set<u16> out;
        const char* w = std::getenv("GCRT_DSP_LLE_WATCH");
        for (char* end; w && *w; w = *end ? end + 1 : end) out.insert(u16(std::strtoul(w, &end, 16)));
        return out;
    }
    const int trace_ = std::getenv("GCRT_DSP_LLE_TRACE") ? std::atoi(std::getenv("GCRT_DSP_LLE_TRACE")) : 0;
};

} // namespace

std::unique_ptr<DspLle> create_dsp_lle(const char* rom_dir, const char* compare_path, std::function<void()> interrupt) {
    std::FILE* compare = nullptr;
    if (compare_path && !(compare = std::fopen(compare_path, "w"))) fatal("GCRT_DSP_COMPARE: cannot write %s", compare_path);
    auto lle = std::make_unique<Lle>(std::move(interrupt), compare);
    active = lle.get();
    if (!lle->init(rom_dir)) {
        active = nullptr;
        return nullptr;
    }
    return lle;
}

} // namespace gcrt

namespace DSP::Host {
using gcrt::active;
u8 ReadHostMemory(u32 addr) { return gcrt::aram()[addr & (gcrt::kAramSize - 1)]; }
void WriteHostMemory(u8 value, u32 addr) { gcrt::aram()[addr & (gcrt::kAramSize - 1)] = value; }
void DMAToDSP(u16* dst, u32 addr, u32 size) {
    addr &= 0x01FFFFFF;
    if (!gcrt::phys_ok(addr, size)) {
        gcrt::log("DSP LLE: DMA from %08x+%x outside RAM\n", addr, size);
        std::memset(dst, 0, size);
        return;
    }
    const u8* p = gcrt::phys(addr);
    for (u32 i = 0; i < size / 2; ++i) dst[i] = u16((p[i * 2] << 8) | p[i * 2 + 1]);
}
void DMAFromDSP(const u16* src, u32 addr, u32 size) {
    addr &= 0x01FFFFFF;
    if (!gcrt::phys_ok(addr, size)) {
        gcrt::log("DSP LLE: DMA to %08x+%x outside RAM\n", addr, size);
        return;
    }
    u8* p = gcrt::phys(addr);
    for (u32 i = 0; i < size / 2; ++i) {
        p[i * 2] = u8(src[i] >> 8);
        p[i * 2 + 1] = u8(src[i]);
    }
    if (active) active->dma_out(addr, src, size / 2);
}
void OSD_AddMessage(std::string, u32) {}
bool OnThread() { return false; }
bool IsWiiHost() { return false; }
void InterruptRequest() {
    if (active) active->interrupt();
}
// The analyzer marks loop ends in the new IRAM; without it every bloop runs once.
void CodeLoaded(DSPCore& dsp, u32 addr, size_t size) {
    addr &= 0x01FFFFFF;
    if (active && gcrt::phys_ok(addr, u32(size))) active->code_loaded(gcrt::phys(addr), size);
    dsp.DSPState().GetAnalyzer().Analyze(dsp.DSPState());
}
void CodeLoaded(DSPCore& dsp, const u8* ptr, size_t size) {
    if (active) active->code_loaded(ptr, size);
    dsp.DSPState().GetAnalyzer().Analyze(dsp.DSPState());
}
} // namespace DSP::Host
