// Replays a DSP recording (include/starlet/dsp/recording.hpp) through Dolphin's DSP LLE
// interpreter running the game's own microcode, and compares mails, interrupts and the main
// memory the recorded model wrote. Every step starts from the recorded state, so a difference
// shows at the step that made it.
//
//   dsp-replay RECORDING ROM_DIR [--max-steps N] [--verbose N] [--dump-steps FILE]
//
// ROM_DIR holds dsp_rom.bin and dsp_coef.bin (Dolphin's free ROM: Data/Sys/GC).
#include "Common/CommonTypes.h"
#include "Core/DSP/DSPCaptureLogger.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"

#include "starlet/dsp/recording.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace DSPReplay {
u64 time_base = 0;
}

namespace {

using starlet::dsp::Event;

// Physical addresses: a console's 24 MiB, or a port's game memory and executable image, up to
// 512 MiB.
constexpr u32 kMainSize = 0x20000000;
constexpr u32 kPhysicalMask = 0x3FFFFFFF;
constexpr u32 kAramSize = 0x01000000;

// calloc leaves the pages untouched until a record reaches them.
struct Free {
    void operator()(u8* p) const { std::free(p); }
};
std::unique_ptr<u8[], Free> zeroed(u32 size) { return std::unique_ptr<u8[], Free>(static_cast<u8*>(std::calloc(size, 1))); }
std::unique_ptr<u8[], Free> mram = zeroed(kMainSize), known = zeroed(kMainSize);
std::vector<u8> aram(kAramSize);

struct Range {
    u32 address, size;
};

struct Stats {
    u64 steps = 0, mails = 0, mail_mismatches = 0, missing_mails = 0, extra_mails = 0;
    u64 irqs_expected = 0, irqs = 0, checked = 0, mismatched = 0, mismatched_steps = 0;
    u64 unchecked_writes = 0, unknown_reads = 0, aram_writes = 0, timeouts = 0, cycles = 0;
    int max_sample_diff = 0;
} stats;

// Per step, filled by the host callbacks.
std::vector<Range> lle_writes;
u64 step_irqs = 0;
u32 first_unknown_read = ~0u;
int verbose = 0;

u32 fnv(const u8* p, u32 n) {
    u32 h = 2166136261u;
    for (u32 i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

class IdleLogger final : public DSP::DSPCaptureLogger {
public:
    // Reads of the CPU mailbox's high half with no mail waiting, since the last reset.
    u64 empty_polls = 0;
    void LogIFXRead(u16 address, u16 value) override {
        if ((address & 0xFF) == DSP::DSP_CMBH && !(value & 0x8000)) ++empty_polls;
    }
    void LogIFXWrite(u16, u16) override {}
    void LogDMA(u16, u32, u16, u16, const u8*) override {}
};

struct Reader {
    std::vector<u8> data;
    size_t at = 0;
    bool done() const { return at >= data.size(); }
    u8 u8_() { return data[at++]; }
    u16 u16_() {
        u16 v = u16(data[at] | (data[at + 1] << 8));
        at += 2;
        return v;
    }
    u32 u32_() {
        u32 v = u32(data[at]) | (u32(data[at + 1]) << 8) | (u32(data[at + 2]) << 16) | (u32(data[at + 3]) << 24);
        at += 4;
        return v;
    }
};

struct Ev {
    Event type;
    u32 a = 0, b = 0;
    size_t bytes = 0;   // offset of the payload in the recording
};

bool cpu_event(Event e) { return e == Event::MailIn || e == Event::Control || e == Event::Aram; }

} // namespace

namespace DSP::Host {
u8 ReadHostMemory(u32 addr) { return aram[addr & (kAramSize - 1)]; }
void WriteHostMemory(u8 value, u32 addr) {
    ++stats.aram_writes;
    aram[addr & (kAramSize - 1)] = value;
}
// Dolphin's CopyFromEmuSwapped and CopyToEmuSwapped copy size / 2 words: an odd last byte is dropped.
void DMAToDSP(u16* dst, u32 addr, u32 size) {
    addr &= kPhysicalMask;
    bool reported = false;
    for (u32 i = 0; i + 1 < size; i += 2) {
        u32 a = addr + i;
        if (a + 1 >= kMainSize) {
            dst[i / 2] = 0;
            continue;
        }
        if ((!known[a] || !known[a + 1]) && first_unknown_read == ~0u) first_unknown_read = a;
        if (!known[a] || !known[a + 1]) {
            ++stats.unknown_reads;
            if (verbose > 2 && !reported) std::printf("  unknown read at %08x in DMA %08x+%x\n", a, addr, size);
            reported = true;
        }
        dst[i / 2] = u16((mram[a] << 8) | mram[a + 1]);
    }
}
void DMAFromDSP(const u16* src, u32 addr, u32 size) {
    addr &= kPhysicalMask;
    for (u32 i = 0; i + 1 < size; i += 2) {
        u32 a = addr + i;
        if (a + 1 >= kMainSize) continue;
        mram[a] = u8(src[i / 2] >> 8);
        mram[a + 1] = u8(src[i / 2]);
        known[a] = known[a + 1] = 1;
    }
    lle_writes.push_back({addr, size & ~1u});
}
void OSD_AddMessage(std::string, u32) {}
bool OnThread() { return false; }
bool IsWiiHost() { return false; }
void InterruptRequest() { ++step_irqs; }
// The analyzer marks loop ends in the new IRAM; without it every bloop runs once.
void CodeLoaded(DSPCore& dsp, u32 addr, size_t size) {
    addr &= kPhysicalMask;
    if (addr + size <= kMainSize)
        std::printf("LLE: microcode loaded from %08x, %zu bytes, hash %08x\n", addr, size,
                    fnv(&mram[addr], u32(size)));
    dsp.DSPState().GetAnalyzer().Analyze(dsp.DSPState());
}
void CodeLoaded(DSPCore& dsp, const u8* ptr, size_t size) {
    std::printf("LLE: microcode loaded, %zu bytes, hash %08x\n", size, fnv(ptr, u32(size)));
    dsp.DSPState().GetAnalyzer().Analyze(dsp.DSPState());
}
} // namespace DSP::Host

namespace {

bool load_rom(const std::string& path, u16* out, size_t bytes) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<u8> b(bytes);
    bool ok = std::fread(b.data(), 1, bytes, f) == bytes;
    std::fclose(f);
    for (size_t i = 0; ok && i < bytes / 2; ++i) out[i] = u16((b[i * 2] << 8) | b[i * 2 + 1]);
    return ok;
}

std::vector<Ev> parse(Reader& r) {
    std::vector<Ev> out;
    while (!r.done()) {
        Ev e{Event(r.u8_())};
        switch (e.type) {
        case Event::MailIn: e.a = r.u32_(); break;
        case Event::Control: e.a = r.u16_(); break;
        case Event::MailOut:
            e.a = r.u32_();
            e.b = r.u8_();
            break;
        case Event::Interrupt: break;
        case Event::Main:
        case Event::Result:
        case Event::Aram:
            e.a = r.u32_();
            e.b = r.u32_();
            e.bytes = r.at;
            r.at += e.b;
            break;
        case Event::Check:
            e.a = r.u32_();
            e.b = r.u32_();
            break;
        case Event::Microcode:
            e.a = r.u32_();
            r.u32_();
            e.b = r.u32_();
            r.u16_();
            break;
        default:
            std::fprintf(stderr, "dsp-replay: bad event %u at %zu\n", unsigned(e.type), r.at - 1);
            std::exit(2);
        }
        if (r.at > r.data.size()) {
            std::fprintf(stderr, "dsp-replay: truncated recording\n");
            out.pop_back();
            break;
        }
        out.push_back(e);
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: dsp-replay RECORDING ROM_DIR [--max-steps N] [--verbose N]\n");
        return 2;
    }
    u64 max_steps = ~0ull;
    const char* dump_path = nullptr;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--max-steps")) max_steps = std::strtoull(argv[i + 1], nullptr, 0);
        else if (!std::strcmp(argv[i], "--verbose")) verbose = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--dump-steps")) dump_path = argv[i + 1];
    }
    Reader r;
    {
        std::FILE* f = std::fopen(argv[1], "rb");
        if (!f) return std::perror(argv[1]), 2;
        std::fseek(f, 0, SEEK_END);
        r.data.resize(size_t(std::ftell(f)));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(r.data.data(), 1, r.data.size(), f) != r.data.size()) return 2;
        std::fclose(f);
    }
    if (r.data.size() < 8 || std::memcmp(r.data.data(), "SDSPREC1", 8)) {
        std::fprintf(stderr, "dsp-replay: not a DSP recording\n");
        return 2;
    }
    r.at = 8;
    const std::vector<Ev> events = parse(r);
    const u8* payload = r.data.data();
    std::FILE* dump = dump_path ? std::fopen(dump_path, "w") : nullptr;

    DSP::DSPInitOptions opts;
    std::string dir = argv[2];
    if (!load_rom(dir + "/dsp_rom.bin", opts.irom_contents.data(), DSP::DSP_IROM_BYTE_SIZE) ||
        !load_rom(dir + "/dsp_coef.bin", opts.coef_contents.data(), DSP::DSP_COEF_BYTE_SIZE)) {
        std::fprintf(stderr, "dsp-replay: no DSP ROM in %s\n", argv[2]);
        return 2;
    }
    opts.core_type = DSP::DSPInitOptions::CoreType::Interpreter;
    auto* idle = new IdleLogger;
    delete opts.capture_logger;
    opts.capture_logger = idle;
    DSP::InitInstructionTable();
    DSP::DSPCore core;
    if (!core.Initialize(opts)) return 2;
    auto& interp = core.GetInterpreter();

    constexpr int kChunk = 64;
    constexpr u64 kStepBudget = 40'000'000;
    // An external interrupt the DSP has masked stays pending in the control register until it
    // unmasks it.
    auto run = [&](int cycles) {
        interp.RunCycles(cycles);
        DSPReplay::time_base += cycles;
        stats.cycles += cycles;
        if (core.DSPState().control_reg & DSP::CR_EXTERNAL_INT) {
            core.CheckExternalInterrupt();
            core.CheckExceptions();
        }
    };
    std::vector<u32> produced;
    auto drain_mail = [&] {
        if (core.PeekMailbox(DSP::Mailbox::DSP) & 0x80000000u) {
            u32 hi = core.ReadMailboxHigh(DSP::Mailbox::DSP);
            u32 lo = core.ReadMailboxLow(DSP::Mailbox::DSP);
            produced.push_back(((hi << 16) | lo) & 0x7FFFFFFFu | 0x80000000u);
            idle->empty_polls = 0;
        }
    };
    auto halted = [&] { return (core.DSPState().control_reg & DSP::CR_HALT) != 0; };

    size_t i = 0;
    // Events before the first CPU event belong to a step with no input.
    while (i < events.size() && stats.steps < max_steps) {
        size_t begin = i;
        size_t end = i + (cpu_event(events[i].type) ? 1 : 0);
        while (end < events.size() && !cpu_event(events[end].type)) ++end;
        const Ev* input = cpu_event(events[begin].type) ? &events[begin] : nullptr;

        std::vector<u32> expected;
        u64 expected_irqs = 0;
        std::vector<Range> checks;
        for (size_t k = begin; k < end; ++k) {
            const Ev& e = events[k];
            switch (e.type) {
            case Event::Main:
                std::memcpy(&mram[e.a], payload + e.bytes, e.b);
                std::memset(&known[e.a], 1, e.b);
                break;
            case Event::MailOut:
                expected.push_back(e.a);
                if (e.b) ++expected_irqs;
                break;
            case Event::Interrupt: ++expected_irqs; break;
            case Event::Check: checks.push_back({e.a, e.b}); break;
            case Event::Microcode:
                std::printf("recording: microcode hash %08x, %u bytes\n", e.a, e.b);
                break;
            default: break;
            }
        }
        std::vector<std::vector<u8>> want;
        for (const Range& c : checks) want.emplace_back(&mram[c.address], &mram[c.address] + c.size);
        for (size_t k = begin; k < end; ++k) {
            const Ev& e = events[k];
            if (e.type != Event::Result) continue;
            for (size_t c = 0; c < checks.size(); ++c) {
                const Range& rg = checks[c];
                u32 lo = std::max(rg.address, e.a), hi = std::min(rg.address + rg.size, e.a + e.b);
                if (lo < hi) std::memcpy(&want[c][lo - rg.address], payload + e.bytes + (lo - e.a), hi - lo);
            }
        }

        produced.clear();
        lle_writes.clear();
        step_irqs = 0;
        first_unknown_read = ~0u;
        u64 spent = 0;
        bool timeout = false;
        if (input) {
            switch (input->type) {
            case Event::MailIn:
                // The CPU waits for the DSP to take the previous mail.
                while ((core.PeekMailbox(DSP::Mailbox::CPU) & 0x80000000u) && spent < kStepBudget) {
                    run(kChunk);
                    spent += kChunk;
                    drain_mail();
                }
                core.WriteMailboxHigh(DSP::Mailbox::CPU, u16(input->a >> 16));
                core.WriteMailboxLow(DSP::Mailbox::CPU, u16(input->a));
                break;
            case Event::Control:
                interp.WriteControlRegister(u16(input->a));
                if (input->a & DSP::CR_EXTERNAL_INT) {
                    core.CheckExternalInterrupt();
                    core.CheckExceptions();
                }
                break;
            case Event::Aram: std::memcpy(&aram[input->a & (kAramSize - 1)], payload + input->bytes, input->b); break;
            default: break;
            }
        }
        // Run until the step's mails and interrupts are out and the DSP waits for the CPU: it
        // polls an empty mailbox from a loop of a few words for kIdleWindow cycles. Microcode
        // also peeks at the mailbox while it works, so a poll alone is not enough. Microcode
        // that waits for an interrupt-driven flag polls no mailbox: kQuietWindow cycles in at
        // most kQuietPcs sampled addresses count as waiting too.
        constexpr u64 kIdleWindow = 8192, kQuietWindow = 65536;
        constexpr u16 kLoopSpan = 16;
        constexpr size_t kQuietPcs = 16;
        u64 window = 0, quiet = 0;
        u16 lo_pc = 0xFFFF, hi_pc = 0;
        std::vector<u16> pcs;
        size_t mails_before = produced.size();
        u64 irqs_before = step_irqs, writes_before = lle_writes.size();
        idle->empty_polls = 0;
        while (spent < kStepBudget) {
            run(kChunk);
            spent += kChunk;
            drain_mail();
            const u16 pc = core.DSPState().pc;
            bool activity = produced.size() != mails_before || step_irqs != irqs_before || lle_writes.size() != writes_before;
            mails_before = produced.size();
            irqs_before = step_irqs;
            writes_before = lle_writes.size();
            if (activity) pcs.clear(), quiet = 0;
            if (std::find(pcs.begin(), pcs.end(), pc) == pcs.end()) pcs.push_back(pc);
            if (pcs.size() > kQuietPcs) {
                pcs.assign(1, pc);
                quiet = 0;
            }
            quiet += kChunk;
            lo_pc = std::min(lo_pc, pc);
            hi_pc = std::max(hi_pc, pc);
            bool outputs = produced.size() >= expected.size() && step_irqs >= expected_irqs;
            if (outputs && quiet >= kQuietWindow) break;
            if (activity || hi_pc - lo_pc > kLoopSpan) {
                window = 0;
                lo_pc = hi_pc = pc;
                idle->empty_polls = 0;
                continue;
            }
            window += kChunk;
            if (outputs && (halted() || (window >= kIdleWindow && idle->empty_polls))) break;
        }
        if (spent >= kStepBudget) {
            timeout = true;
            ++stats.timeouts;
        }

        bool bad = timeout;
        ++stats.steps;
        stats.irqs_expected += expected_irqs;
        stats.irqs += step_irqs;
        if (step_irqs != expected_irqs) bad = true;
        size_t n = std::min(produced.size(), expected.size());
        stats.mails += n;
        for (size_t k = 0; k < n; ++k)
            if (produced[k] != expected[k]) {
                ++stats.mail_mismatches;
                bad = true;
            }
        if (produced.size() < expected.size()) stats.missing_mails += expected.size() - produced.size(), bad = true;
        if (produced.size() > expected.size()) stats.extra_mails += produced.size() - expected.size(), bad = true;

        u64 step_mismatch = 0;
        u32 first_mismatch = ~0u;
        int step_max = 0;
        for (size_t c = 0; c < checks.size(); ++c) {
            const Range& rg = checks[c];
            stats.checked += rg.size;
            int shown = 0;
            for (u32 k = 0; k < rg.size; ++k) {
                if (mram[rg.address + k] == want[c][k]) continue;
                const u32 word = k & ~1u;
                if (verbose > 2 && shown < 24 && word + 1 < rg.size && (k == word || mram[rg.address + word] == want[c][word])) {
                    if (!shown++) std::printf("  range %08x+%x:\n", rg.address, rg.size);
                    std::printf("    +%03x lle %04x model %04x\n", word, (mram[rg.address + word] << 8) | mram[rg.address + word + 1],
                                (want[c][word] << 8) | want[c][word + 1]);
                }
                ++step_mismatch;
                if (first_mismatch == ~0u) first_mismatch = rg.address + k;
                u32 even = k & ~1u;
                if (even + 1 < rg.size) {
                    int got = s16((mram[rg.address + even] << 8) | mram[rg.address + even + 1]);
                    int exp = s16((want[c][even] << 8) | want[c][even + 1]);
                    step_max = std::max(step_max, std::abs(got - exp));
                }
            }
            std::memcpy(&mram[rg.address], want[c].data(), rg.size);
        }
        u64 unchecked = 0;
        for (const Range& w : lle_writes)
            for (u32 a = w.address; a < w.address + w.size; ++a) {
                bool inside = false;
                for (const Range& c : checks)
                    if (a >= c.address && a < c.address + c.size) {
                        inside = true;
                        break;
                    }
                if (!inside) {
                    if (verbose > 2) std::printf("  write outside the checked ranges at %08x in DMA %08x+%x\n", a, w.address, w.size);
                    ++unchecked;
                }
            }
        stats.unchecked_writes += unchecked;
        if (step_mismatch) {
            ++stats.mismatched_steps;
            stats.mismatched += step_mismatch;
            stats.max_sample_diff = std::max(stats.max_sample_diff, step_max);
            bad = true;
        }
        if (unchecked || first_unknown_read != ~0u) bad = true;
        if (dump || (bad && verbose > 0)) {
            std::FILE* out = dump ? dump : stdout;
            std::fprintf(out, "step %llu input %s %08x: mails %zu/%zu irq %llu/%llu bytes %llu differ (first %08x, max s16 %d)"
                         " unchecked %llu unknown-read %08x cycles %llu%s\n",
                         (unsigned long long)stats.steps - 1,
                         !input ? "-" : input->type == Event::MailIn ? "mail" : input->type == Event::Control ? "cr" : "aram",
                         input ? input->a : 0, produced.size(), expected.size(), (unsigned long long)step_irqs,
                         (unsigned long long)expected_irqs, (unsigned long long)step_mismatch, first_mismatch, step_max,
                         (unsigned long long)unchecked, first_unknown_read, (unsigned long long)spent,
                         timeout ? " TIMEOUT" : "");
            if (verbose > 1)
                for (size_t k = 0; k < std::max(produced.size(), expected.size()); ++k)
                    std::fprintf(out, "  mail %08x expected %08x\n", k < produced.size() ? produced[k] : 0,
                                 k < expected.size() ? expected[k] : 0);
        }
        i = end;
    }
    if (dump) std::fclose(dump);
    std::printf("steps %llu, DSP cycles %llu\n", (unsigned long long)stats.steps, (unsigned long long)stats.cycles);
    std::printf("mails %llu compared, %llu differ, %llu missing, %llu extra\n", (unsigned long long)stats.mails,
                (unsigned long long)stats.mail_mismatches, (unsigned long long)stats.missing_mails,
                (unsigned long long)stats.extra_mails);
    std::printf("interrupts %llu, recorded %llu\n", (unsigned long long)stats.irqs,
                (unsigned long long)stats.irqs_expected);
    std::printf("memory %llu bytes checked, %llu differ in %llu steps, max s16 difference %d\n",
                (unsigned long long)stats.checked, (unsigned long long)stats.mismatched,
                (unsigned long long)stats.mismatched_steps, stats.max_sample_diff);
    std::printf("LLE writes outside the recorded ranges %llu bytes, reads of unrecorded memory %llu words, ARAM writes %llu, timeouts %llu\n",
                (unsigned long long)stats.unchecked_writes, (unsigned long long)stats.unknown_reads,
                (unsigned long long)stats.aram_writes, (unsigned long long)stats.timeouts);
    bool exact = !stats.mail_mismatches && !stats.missing_mails && !stats.extra_mails && !stats.mismatched &&
                 stats.irqs == stats.irqs_expected && !stats.unchecked_writes && !stats.unknown_reads && !stats.timeouts;
    std::printf("%s\n", exact ? "MATCH" : "DIFFERENT");
    return exact ? 0 : 1;
}
