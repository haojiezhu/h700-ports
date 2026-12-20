// Signal path of the JAudio DSP microcode family: Luigi's Mansion's early microcode
// (IRAM hash 0x64d75375) and Super Mario Sunshine's JASystem one (0x9a483303).
//
// Behaviour follows Sunshine's microcode as the doldecomp/sms annotated source documents
// it (libs/JSystem/src/sms_jdsp.ds assembles to the bytes in the DOL). Luigi's Mansion's
// upload shares that code word for word for decoding, resampling, filters, the six-send
// mixer, master level, effect lines and the modulated delay; where it differs (listed
// at Variant::Early below) its own words were read through the same mnemonics.
//
// The model keeps the microcode's 4K-word data memory: buses, the voice block, effect
// lines and scratch sit at their DSP addresses, so sends reach whatever address the CPU
// names. Arithmetic is the DSP's: 16x16 products (doubled where the microcode selects
// that), 40-bit accumulators, round-half-even where a product moves to an accumulator's
// high part, saturation where the microcode runs in 40-bit mode (voice mixing, decoding,
// resampling, master level) and wrap-around where it runs in 16-bit mode (bus folds,
// effect lines, FIR filters).
//
// Variant::Early differs from Sunshine's: no automatic (positional) mixer, so every
// voice uses its six sends; each block starts the fronts as the previous block's rear
// left and its complement (no rear-right or rear-effect folds); the modulated delay
// reads bus 0x0B00 (ring 0x0B60) and main-memory PCM goes through scratch 0x0A00; setup
// reads 0x200 table words (no sine table); sources 0x05 and 0x10 generate nothing; the
// general AFC reader always loops; every voice is fetched (no active mask). The microcode reads
// only the first two words, enabled and done, of a voice it skips, and the next voice's fetch
// overwrites the rest, so the model reads just those two, except from the table's last block.
//
// Variant::AnimalCrossing (IRAM hash 0xc94d7207) is Luigi's Mansion's microcode with the AFC
// reader of Sunshine's: source 0x05 is 5-byte AFC, and the reader stops a done voice and one
// that reaches its end without a loop.
//
// The later JASystem microcode (Variant::WindWaker, IRAM hash 0xb7f560f5, and
// Variant::Pikmin2, 0x7d3da25c, from the uploads in those games) was read from its own
// words and checked against Dolphin's DSP LLE. It differs from Sunshine's: the fronts start
// cleared and take the previous block's rear buses, each scaled by 0x6784 and (Wind Waker
// only) high-pass filtered, through the fold-down; no rear-right fold at block end; the
// master level is unsigned; both AFC formats go through one reader that decodes whole
// blocks into the raw buffer; no automatic-mixer copy word; Pikmin 2's positional gains
// are doubled once more; a pan word with bit 15 set silences the positional fronts.
//
// Variant::Galaxy (Super Mario Galaxy, IRAM hash 0x3591f8b3) is Pikmin 2's with these changes:
// no distortion filter; sample data is in main memory, addressed from a base the CPU sets
// (command 14), and each reader DMAs it into data memory (AFC 0x40 bytes per block into 0x0B20,
// PCM8 into 0x0780, PCM16 just past the raw buffer's write point); every block moves each effect
// line's last 8 samples to its head and clears the rest; an effect line adds its ring block at
// 0x7FFF through scratch 0x0580; the rear effect buses are 0x0BE0 and 0x0C40. The render command
// also carries four-channel output addresses, which Galaxy leaves zero (the only mode modelled).
//
// Variant::TwilightPrincess (IRAM hash 0x395266e1) is Galaxy's microcode with Pikmin 2's sample
// readers (ARAM through the accelerator) and its distortion filter.
#include "jaudio_dsp.hpp"

#include "jaudio.hpp"

#include <algorithm>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <cstdio>
#include <cstring>

namespace starlet::dsp {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

// DSP data memory, word addresses.
enum : u16 {
    RESAMPLE_COEFS = 0x000, PATTERN_0 = 0x100, PATTERN_1 = 0x140, PATTERN_2 = 0x180, PATTERN_3 = 0x1C0,
    SINE_TABLE = 0x200, AFC_COEFS = 0x300, FX_LINE = 0x390, FX_RING_INDEX = 0x3A4, FX_PARAMS = 0x3A8,
    COEF_SCRATCH = 0x3E8, MD_WRITE = 0x3F0, MD_READ = 0x3F1, MD_DIRECTION = 0x3F2, MD_THRESHOLD_0 = 0x3F3,
    MD_THRESHOLD_1 = 0x3F4, MD_STEP = 0x3F5, MD_FRACTION = 0x3F6, MD_STEP_DELTA = 0x3F7, SAVED_HELD_SAMPLE = 0x3F8,
    // Voice block, DMA'd from the CPU's 0x180-byte channel; the first 0x80 words go back.
    VOICE = 0x400, V_ENABLED = 0x400, V_DONE = 0x401, V_PITCH = 0x402, V_RESET = 0x404, V_END_REACHED = 0x405,
    V_PAUSED = 0x406, V_DELAY_COUNT = 0x407, V_SENDS = 0x408, V_PAN = 0x428, V_FX = 0x429, V_AM_CURRENT = 0x42A,
    V_AM_TARGET = 0x42B, V_AUTO_MIXER = 0x42C, V_AUTO_MIXER_COPY = 0x42D, V_PHASE = 0x430, V_AFC_INDEX = 0x431,
    V_AFC_COUNT = 0x432, V_HELD = 0x433, V_POSITION = 0x434, V_BLOCK = 0x436, V_ARAM = 0x438, V_REMAINING = 0x43A,
    V_RESAMPLE_HISTORY = 0x43C, V_FIR_HISTORY = 0x440, V_IIR_HISTORY = 0x454, V_AFC_DECODED = 0x458,
    V_AFC_OLDER = 0x466, V_AFC_NEWER = 0x467, V_DELAY_HISTORY_END = 0x477, V_DIST_Y = 0x478, V_DIST_X = 0x479,
    V_TYPE = 0x480, V_LOOP = 0x481, V_LOOP_NEWER = 0x482, V_LOOP_OLDER = 0x483, V_FILTER = 0x484, V_STOP = 0x485,
    V_LOOP_START = 0x488, V_END = 0x48A, V_BASE = 0x48C, V_FIR_COEFS = 0x490, V_IIR_COEFS = 0x4A4,
    V_DIST_COEF = 0x4A8,
    ACTIVE_MASK = 0x4FC, VOICE_OUT = 0x520, RAW = 0x580,
    BUS_AUX_CENTER = 0x9A0, BUS_REAR_LEFT_FX = 0xC00, BUS_REAR_RIGHT_FX = 0xC50, BUS_REAR_RIGHT = 0xCA0,
    BUS_FRONT_LEFT = 0xD00, BUS_FRONT_RIGHT = 0xD60, BUS_FX_0 = 0xDC0, BUS_FRONT_LEFT_FX = 0xE80,
    BUS_FRONT_RIGHT_FX = 0xEE0, BUS_REAR_LEFT = 0xF40, BUS_AUX_RIGHT_SUBTRACT = 0xFA0,
    // Sunshine: modulated-delay bus, its ring, and positional gains / main-memory PCM scratch.
    // Early: the modulated delay uses 0x0B00 and main-memory PCM 0x0A00.
    SCRATCH_A00 = 0xA00, SCRATCH_B00 = 0xB00,
    // Later variants: the fold-down's biquad coefficients and each rear bus's filter state.
    BIQUAD_COEFS = 0x4E8, BIQUAD_LEFT = 0x4EC, BIQUAD_RIGHT = 0x4F4, AFC_RESETS = 0x4FB,
    // Early: the resampler's coefficient offsets, written on the voice side.
    INDEX_SCRATCH = 0xC00,
    // Galaxy: four-channel output words, the sample base, the effect ring and PCM8 DMA buffers,
    // the rear effect buses.
    FOUR_CHANNEL = 0x374, SAMPLE_BASE = 0x37D, FX_SCRATCH = 0x580, PCM8_SCRATCH = 0x780,
    BUS_REAR_LEFT_FX_GALAXY = 0xBE0, BUS_REAR_RIGHT_FX_GALAXY = 0xC40,
};

enum : u16 {
    SOURCE_AFC_LQ = 0x05, SOURCE_PCM8_ARAM = 0x08, SOURCE_AFC_HQ = 0x09, SOURCE_PCM16_ARAM = 0x10,
    SOURCE_PCM16_MRAM_DIRECT = 0x20, SOURCE_PCM16_MRAM_RESAMPLED = 0x21,
};

constexpr int kBlock = 80;
constexpr s16 kUnity = 0x7FFF, kRearCross = static_cast<s16>(0xB820);   // Dolby surround fold-down
constexpr u16 kPositionalDestinations[8] = {
    BUS_FRONT_LEFT, BUS_FRONT_RIGHT, BUS_REAR_LEFT, BUS_REAR_RIGHT,
    BUS_FRONT_LEFT_FX, BUS_FRONT_RIGHT_FX, BUS_REAR_LEFT_FX, BUS_REAR_RIGHT_FX,
};
constexpr u16 kGalaxyPositionalDestinations[8] = {
    BUS_FRONT_LEFT, BUS_FRONT_RIGHT, BUS_REAR_LEFT, BUS_REAR_RIGHT,
    BUS_FRONT_LEFT_FX, BUS_FRONT_RIGHT_FX, BUS_REAR_LEFT_FX_GALAXY, BUS_REAR_RIGHT_FX_GALAXY,
};

// 40-bit accumulator values are kept sign-extended in an int64.
inline s64 wrap40(s64 v) { return static_cast<s64>(static_cast<u64>(v) << 24) >> 24; }
// Middle word as the register holds it.
inline s16 mid(s64 acc) { return static_cast<s16>(static_cast<u16>(static_cast<u64>(acc) >> 16)); }
// Middle word as a 40-bit-mode read gives it: clamped when the value exceeds 32 bits.
inline s16 mid_sat(s64 acc) {
    acc = wrap40(acc);
    if (acc > INT32_MAX) return 0x7FFF;
    if (acc < INT32_MIN) return -0x8000;
    return static_cast<s16>(acc >> 16);
}
// Product moved to the high part with rounding: nearest, ties to even.
inline s64 round_mid(s64 p) { return (p + ((p & 0x10000) ? 0x8000 : 0x7FFF)) & ~static_cast<s64>(0xFFFF); }

} // namespace

JaudioDsp::JaudioDsp(Host& host, Variant variant, const Options& options)
    : host_(host), variant_(variant), verbosity_(options.verbosity), skip_voices_(options.skip_voices),
      full_reads_(options.full_reads) {}

void JaudioDsp::reset() {
    for (auto& w : m_) w = 0;
    if (later()) {
        // The boot's two coefficient sets; the fold-down uses only the first.
        static constexpr u16 kFirst[4] = {0x8240, 0x7FFF, 0x7DBF, 0x843F}, kSecond[4] = {0xB23B, 0x7FFF, 0x4DC4, 0xD808};
        std::copy(kFirst, kFirst + 4, &m_[BIQUAD_COEFS]);
        std::copy(kSecond, kSecond + 4, &m_[BIQUAD_COEFS + 8]);
    }
    job_ = nullptr;
    frame_split_ = true;
    pending_ = false;
}

// ---- Data memory and DMA ----------------------------------------------------------------
void JaudioDsp::dma_in(u32 mram, u32 dram, u32 words, DmaData data) {
    dram &= 0xFFF;
    u16 wrapped[0x1000];
    const bool wraps = dram + words > 0x1000;
    if (words > 0x1000) return report("DMA of %u words", words);
    u16* to = wraps ? wrapped : &m_[dram];
    if (!host_.read_main(mram, to, words, data)) {
        std::fill(to, to + words, u16(0));
        report("DMA from %08x outside RAM", mram);
    }
    if (wraps)
        for (u32 i = 0; i < words; ++i) m_[(dram + i) & 0xFFF] = wrapped[i];
}
void JaudioDsp::dma_out(u32 mram, u32 dram, u32 words, DmaData data) {
    dram &= 0xFFF;
    const u16* from = &m_[dram];
    u16 wrapped[0x100];
    if (dram + words > 0x1000) {
        if (words > 0x100) return report("DMA of %u words", words);
        for (u32 i = 0; i < words; ++i) wrapped[i] = m_[(dram + i) & 0xFFF];
        from = wrapped;
    }
    if (!host_.write_main(mram, from, words, data)) report("DMA to %08x outside RAM", mram);
}
void JaudioDsp::copy_words(u32 from, u32 to, u32 count) {
    for (u32 i = 0; i < count; ++i) m_[(to + i) & 0xFFF] = m_[(from + i) & 0xFFF];
}
// Anomalies the microcode would not survive cleanly; logged a few times.
void JaudioDsp::report(const char* what, u32 value) const {
    if (reports_.fetch_add(1, std::memory_order_relaxed) >= 16) return;
    char text[128];
    std::snprintf(text, sizeof text, what, value);
    logf(host_, "DSP: JAudio: %s", text);
}
// Sample accelerator reading ARAM sequentially from a byte address.
JaudioDsp::u8 JaudioDsp::accel8() {
    if (galaxy()) {
        const u32 at = accel_++ - window_start_;
        return at < window_size_ ? window_[at] : 0;
    }
    if (!aram_) aram_ = host_.aram();
    return aram_[accel_++ & (kAramBytes - 1)];
}
JaudioDsp::s16 JaudioDsp::accel16() {
    u32 a = accel_ & (kAramBytes - 2);
    accel_ = a + 2;
    if (!aram_) aram_ = host_.aram();
    return static_cast<s16>((aram_[a] << 8) | aram_[a + 1]);
}

// ---- Commands and blocks ----------------------------------------------------------------
void JaudioDsp::setup(u16 voices, u32 voice_table, u32 tables, u32 adpcm, u32 effects) {
    materialize();
    voice_table_ = voice_table;
    fx_table_ = effects;
    dma_in(tables, RESAMPLE_COEFS, early() ? 0x200 : 0x280, DmaData::table);
    dma_in(adpcm, AFC_COEFS, 0x20, DmaData::table);
    voice_count_ = voices;
    init_modulated_delay();
}

void JaudioDsp::begin_frame(u32 left, u32 right, u16 level, Synthesis* job) {
    const u16* params = &m_[FX_PARAMS];
    if (job) {
        // The parameters as the CPU left them now; an effect send outside the buses keeps
        // the frame unsplit.
        Synthesis& s = *job;
        const bool read = host_.read_main(fx_table_, s.fx, 0x40, DmaData::effects);
        if (!read) std::fill(s.fx, s.fx + 0x40, u16(0));
        frame_split_ = true;
        for (int line = 0; line < 4; ++line) {
            const u16* q = &s.fx[line * 16];
            if (q[0] && ((q[4] && !separable_bus(q[4])) || (q[6] && !separable_bus(q[6])))) frame_split_ = false;
        }
        if (frame_split_) {
            if (!read) report("DMA from %08x outside RAM", fx_table_);
            defer(job);
            s.frame = true;
            s.left = left;
            s.right = right;
            s.level = static_cast<s16>(level);
            params = s.fx;
        }
    }
    if (!job_) {
        materialize();
        out_left_ = left;
        out_right_ = right;
        master_gain_ = later() ? s32(level) : s32(s16(level));
        dma_in(fx_table_, FX_PARAMS, 0x40, DmaData::effects);
    }
    if (verbosity_ > 2)
        for (int line = 0; line < 4; ++line) {
            const u16* p = params + line * 16;
            if (std::equal(p, p + 16, logged_fx_[line])) continue;
            std::copy(p, p + 16, logged_fx_[line]);
            logf(host_,
                 "DSP: JAudio effect line %d: flags %x ring %u blocks at %08x, sends %04x:%04x %04x:%04x, "
                 "FIR %04x %04x %04x %04x %04x %04x %04x %04x",
                 line, p[0], p[1], (u32(p[2]) << 16) | p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11],
                 p[12], p[13], p[14], p[15]);
        }
}

void JaudioDsp::set_active_mask(u32 high, u32 low) {
    m_[ACTIVE_MASK] = static_cast<u16>(high >> 16);
    m_[ACTIVE_MASK + 1] = static_cast<u16>(high);
    m_[ACTIVE_MASK + 2] = static_cast<u16>(low >> 16);
    m_[ACTIVE_MASK + 3] = static_cast<u16>(low);
}

void JaudioDsp::set_group_map(u16 group, u16 map) { m_[(ACTIVE_MASK + group) & 0xFFF] = map; }

void JaudioDsp::set_sample_base(u32 address) { w32(SAMPLE_BASE, address & 0x7FFFFFFF); }
void JaudioDsp::set_four_channel(u32 front, u32 rear) {
    w32(FOUR_CHANNEL, front & 0x7FFFFFFF);
    w32(FOUR_CHANNEL + 2, rear & 0x7FFFFFFF);
}
bool JaudioDsp::four_channel() const { return galaxy_mix() && m_[FOUR_CHANNEL]; }

void JaudioDsp::prepare_block() {
    if (job_) job_->prepared = true;
    else prepare_buses();
    update_patterns();
    if (early()) host_.checkpoint(m_);
}

void JaudioDsp::prepare_buses() {
    if (early()) {
        // Fronts start as the previous block's rear left and its complement.
        for (int n = 0; n < kBlock; ++n) {
            u16 x = m_[BUS_REAR_LEFT + n];
            m_[BUS_FRONT_LEFT + n] = x;
            m_[BUS_FRONT_RIGHT + n] = static_cast<u16>(~x);
        }
        for (u16 bus : {BUS_REAR_RIGHT, BUS_REAR_LEFT, BUS_AUX_RIGHT_SUBTRACT, SCRATCH_B00, BUS_AUX_CENTER})
            for (int n = 0; n < kBlock; ++n) m_[bus + n] = 0;
    } else if (later()) {
        // Fronts start cleared and take the previous block's rear left and rear right through
        // the fold-down.
        for (u16 bus : {BUS_FRONT_LEFT, BUS_FRONT_RIGHT})
            for (int n = 0; n < kBlock; ++n) m_[bus + n] = 0;
        if (!four_channel()) fold_rears();
        for (u16 bus : {BUS_REAR_RIGHT, BUS_REAR_LEFT, BUS_AUX_RIGHT_SUBTRACT, SCRATCH_A00, BUS_AUX_CENTER})
            for (int n = 0; n < kBlock; ++n) m_[bus + n] = 0;
        if (galaxy_mix())
            for (int line = 0; line < 4; ++line) {
                const u16 work = static_cast<u16>(BUS_FX_0 + line * 0x60);
                copy_words(work + kBlock, work, 8);
                std::fill(&m_[work + 8], &m_[work + 8 + kBlock], u16(0));
            }
    } else {
        // Fronts start as the previous block's rear left (delayed 80 samples) and the
        // second half of its rear right (delayed 40), matrixed.
        copy_scaled(BUS_REAR_LEFT, BUS_FRONT_LEFT, kBlock, kUnity);
        copy_scaled(BUS_REAR_LEFT, BUS_FRONT_RIGHT, kBlock, kRearCross);
        add_scaled(BUS_REAR_RIGHT + 40, BUS_FRONT_LEFT, 40, kRearCross);
        add_scaled(BUS_REAR_RIGHT + 40, BUS_FRONT_RIGHT, 40, kUnity);
        for (u16 bus : {BUS_REAR_RIGHT, BUS_REAR_LEFT, BUS_AUX_RIGHT_SUBTRACT, SCRATCH_A00, BUS_AUX_CENTER})
            for (int n = 0; n < kBlock; ++n) m_[bus + n] = 0;
    }
    prepare_effects();
}

// Later variants: the previous block's rear left and rear right, each scaled by 0x6784 and
// (Wind Waker only) high-pass filtered, into the fronts.
void JaudioDsp::fold_rears() {
    copy_scaled(BUS_REAR_LEFT, SCRATCH_B00, kBlock, 0x6784);
    if (variant_ == Variant::WindWaker) biquad(BIQUAD_COEFS, BIQUAD_LEFT, SCRATCH_B00);
    add_scaled(SCRATCH_B00, BUS_FRONT_LEFT, kBlock, kUnity);
    add_scaled(SCRATCH_B00, BUS_FRONT_RIGHT, kBlock, kRearCross);
    copy_scaled(BUS_REAR_RIGHT, SCRATCH_B00, kBlock, 0x6784);
    if (variant_ == Variant::WindWaker) biquad(BIQUAD_COEFS, BIQUAD_RIGHT, SCRATCH_B00);
    add_scaled(SCRATCH_B00, BUS_FRONT_LEFT, kBlock, 0x47E0);
    add_scaled(SCRATCH_B00, BUS_FRONT_RIGHT, kBlock, static_cast<s16>(0x8001));
}

void JaudioDsp::render_voices() {
    if (skip_voices_) return;
    for (u32 i = 0; i < voice_count_; ++i) {
        if (early()) {
            render_voice(voice_table_ + i * 0x180, full_reads_ || i + 1 == voice_count_);
            host_.checkpoint(m_);
        } else {
            render_voice_at(i);
        }
    }
}

void JaudioDsp::render_voice_at(u32 index) {
    if (skip_voices_) return;
    const u16 mask = m_[(ACTIVE_MASK + (index >> 4)) & 0xFFF];
    if ((mask << (index & 15)) & 0x8000) render_voice(voice_table_ + index * 0x180);
}

void JaudioDsp::finish_block() {
    if (job_) job_->finished = true;
    else finish_buses();
    if (early()) host_.checkpoint(m_);
}

void JaudioDsp::finish_buses() {
    modulated_delay();
    add_scaled(BUS_AUX_CENTER, BUS_FRONT_LEFT, kBlock, 0x5A82);
    add_scaled(BUS_AUX_CENTER, BUS_FRONT_RIGHT, kBlock, 0x5A82);
    if (variant_ == Variant::Jasystem) {
        add_scaled(BUS_REAR_RIGHT, BUS_FRONT_LEFT + 40, 40, kRearCross);
        add_scaled(BUS_REAR_RIGHT, BUS_FRONT_RIGHT + 40, 40, kUnity);
    }
    master_gain(BUS_FRONT_LEFT);
    dma_out(out_left_, BUS_FRONT_LEFT, kBlock, DmaData::output);
    add_scaled(BUS_AUX_RIGHT_SUBTRACT, BUS_FRONT_RIGHT, kBlock, static_cast<s16>(0x8000));
    master_gain(BUS_FRONT_RIGHT);
    dma_out(out_right_, BUS_FRONT_RIGHT, kBlock, DmaData::output);
    out_left_ += 0xA0;
    out_right_ += 0xA0;
    finish_effects();
}

// ---- Split between threads -------------------------------------------------------------------
void JaudioDsp::set_drain(std::function<void()> drain) { drain_ = std::move(drain); }

void JaudioDsp::defer(Synthesis* job) {
    if (job_ || !frame_split_) return;
    job->frame = job->prepared = job->finished = false;
    job->coefs_taken = false;
    job->mixes.clear();
    job->resamples.clear();
    job->samples.clear();
    job_ = job;
}

JaudioDsp::Synthesis* JaudioDsp::take_finished() {
    if (!job_ || !job_->finished) return nullptr;
    Synthesis* job = job_;
    job_ = nullptr;
    return job;
}

void JaudioDsp::undefer() {
    if (!job_) return;
    materialize();
    Synthesis* job = job_;
    job_ = nullptr;
    drain_();
    synthesize(*job);
    job->frame = job->prepared = job->finished = false;
}

void JaudioDsp::synthesize(Synthesis& s) {
    for (const Synthesis::Resample& r : s.resamples)
        interpolate(reinterpret_cast<const s16*>(s.coefs), &s.samples[r.raw], r.phase, r.pitch, 0, kBlock,
                    &s.samples[r.out]);
    if (s.frame) {
        std::copy(s.fx, s.fx + 0x40, &m_[FX_PARAMS]);
        out_left_ = s.left;
        out_right_ = s.right;
        master_gain_ = s.level;
    }
    if (s.prepared) prepare_buses();
    for (const Synthesis::Mix& x : s.mixes) mix_samples(&s.samples[x.samples], x.bus, x.gain, x.delta);
    if (s.finished) finish_buses();
}

// Destinations a recorded mix may name: bus memory, not wrapping, clear of the early
// resampler scratch.
bool JaudioDsp::separable_bus(u16 bus) const {
    u32 at = bus & 0xFFF;
    if (early() && at < INDEX_SCRATCH + kBlock && at + kBlock > INDEX_SCRATCH) return false;
    return (at >= 0x900 && at + kBlock <= 0xB00) || (at >= 0xC00 && at + kBlock <= 0x1000);
}

// Whether the voice in the voice block stays on the voice side: raw samples below 0x900,
// main-memory PCM scratch inside 0xB00-0xBFF, no generator that reads the 0x0CA0 bus, at
// most 8 FIR taps (more spill the coefficients into the modulated delay's words), delay
// history inside the voice block, sends to bus memory.
bool JaudioDsp::separable_voice() const {
    if (!m_[V_PAUSED]) {
        u16 type = m_[V_TYPE];
        u32 needed = (u32(m_[V_PHASE]) + 80u * m_[V_PITCH]) >> 12;
        bool sampled = type == SOURCE_AFC_HQ || type == SOURCE_AFC_LQ || type == SOURCE_PCM8_ARAM ||
                       type == SOURCE_PCM16_ARAM || type == SOURCE_PCM16_MRAM_RESAMPLED;
        if (sampled && RAW + needed + 32 > 0x900) return false;
        if (type == SOURCE_PCM16_MRAM_RESAMPLED && needed + 2 > 0x100) return false;
        if (!sampled && type != SOURCE_PCM16_MRAM_DIRECT && ((type & 0x3F) == 0x02 || (type & 0x3F) == 0x0A))
            return false;
    }
    if ((m_[V_FILTER] & 0x1F) > 8) return false;
    if (m_[V_AUTO_MIXER]) return true;
    if (m_[V_DELAY_COUNT] > V_DELAY_HISTORY_END + 1 - VOICE) return false;
    for (int k = 0; k < 6; ++k)
        if (u16 bus = m_[V_SENDS + k * 4]; bus && !separable_bus(bus)) return false;
    return true;
}

// A mix into a bus: run here, or recorded with the source as it is now.
JaudioDsp::s16 JaudioDsp::mix(u16 src, u16 dst, s16 gain, s32 delta) {
    if (!job_) return mix_ramp(src, dst, gain, delta);
    if (gain == 0 && delta == 0) return gain;
    return record(capture(src), dst, gain, delta);
}
JaudioDsp::u32 JaudioDsp::capture(u16 src) {
    std::vector<s16>& samples = job_->samples;
    if (voice_out_ != kNone) {
        // Output words from the DSP thread's resampling, after the words before them as
        // they are now: one window per voice, as no send writes it.
        if (!prefix_taken_) {
            for (u32 n = 0; n < voice_prefix_; ++n)
                samples[voice_out_ - voice_prefix_ + n] = rs(VOICE_OUT - voice_prefix_ + n);
            prefix_taken_ = true;
        }
        return voice_out_ - u16(VOICE_OUT - src);
    }
    const u32 at = static_cast<u32>(samples.size());
    samples.resize(at + kBlock);
    for (int n = 0; n < kBlock; ++n) samples[at + n] = rs(src + n);
    return at;
}
// The gain mix_ramp returns.
JaudioDsp::s16 JaudioDsp::record(u32 samples, u16 dst, s16 gain, s32 delta) {
    if (gain == 0 && delta == 0) return gain;
    job_->mixes.push_back({samples, dst, gain, delta});
    return mid_sat(wrap40((s64(gain) << 16) + 32 * s64(delta)));
}

// ---- Bus arithmetic ------------------------------------------------------------------------
// The middle word of acc << 16 plus a product rounded to its high part: those bits of the
// sum depend only on the product's low 32 bits, so 32-bit wrap-around gives the same word.
static inline u16 add_rounded(u16 acc, u32 product) {
    return static_cast<u16>(acc + ((product + 0x7FFF + ((product >> 16) & 1)) >> 16));
}
static inline u32 doubled(s16 a, s16 b) { return static_cast<u32>(s32(a) * b) << 1; }

// count words from src on, following the address wrap.
void JaudioDsp::load(u16 src, int count, s16* out) const {
    const u32 at = src & 0xFFF;
    if (at + count <= 0x1000) std::memcpy(out, &m_[at], count * sizeof(u16));
    else
        for (int n = 0; n < count; ++n) out[n] = rs(src + n);
}
// dst = gain * src, doubled product, rounded; 16-bit mode.
void JaudioDsp::copy_scaled(u16 src, u16 dst, int count, s16 gain) {
    s16 in[kBlock];
    load(src, count, in);
    if (u16* out = words(dst, count)) {
        for (int n = 0; n < count; ++n) out[n] = add_rounded(0, doubled(gain, in[n]));
        return;
    }
    for (int n = 0; n < count; ++n) m_[(dst + n) & 0xFFF] = add_rounded(0, doubled(gain, in[n]));
}
// dst += gain * src, doubled product, rounded; 16-bit mode, so the sum wraps.
void JaudioDsp::add_scaled(u16 src, u16 dst, int count, s16 gain) {
    s16 in[kBlock];
    load(src, count, in);
    if (u16* out = words(dst, count)) {
        for (int n = 0; n < count; ++n) out[n] = add_rounded(out[n], doubled(gain, in[n]));
        return;
    }
    for (int n = 0; n < count; ++n) {
        u16& w = m_[(dst + n) & 0xFFF];
        w = add_rounded(w, doubled(gain, in[n]));
    }
}
// Each sample's gain for mix_ramp below; returns the final accumulator. Sample n takes the
// gain after kRampSteps[n] steps. The middle word ignores the bits the 40-bit wrap changes,
// and 32 steps of a 32-bit delta from a 16.16 gain stay inside 40 bits.
static constexpr u8 kRampSteps[kBlock] = {
    0,  0,  0,  1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,  6,  7,  7,  8,  8,  9,
    9,  10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18, 19,
    19, 20, 20, 21, 21, 22, 22, 23, 23, 24, 24, 25, 25, 26, 26, 27, 27, 28, 28, 29,
    29, 30, 30, 31, 31, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32,
};
static s64 ramp(s16 gain, s32 delta, s16* k) {
    const u32 g = static_cast<u32>(s32(gain)) << 16, d = static_cast<u32>(delta);
    for (int n = 0; n < kBlock; ++n) k[n] = static_cast<s16>((g + kRampSteps[n] * d) >> 16);
    return (s64(gain) << 16) + 32 * s64(delta);
}
// dst += gain * src / 65536 with saturation. The gain (a 16.16 accumulator) steps by delta
// after every second sample from the second on, 32 times: sample 0 and samples 2k + 1 and
// 2k + 2 take gain + k * delta, samples 65 to 79 gain + 32 * delta. Returns the last gain.
JaudioDsp::s16 JaudioDsp::mix_ramp(u16 src, u16 dst, s16 gain, s32 delta) {
    if ((src & 0xFFF) + kBlock <= 0x1000)
        return mix_samples(reinterpret_cast<const s16*>(&m_[src & 0xFFF]), dst, gain, delta);
    if (gain == 0 && delta == 0) return gain;
    s16 k[kBlock];
    const s64 g = ramp(gain, delta, k);
    for (int n = 0; n < kBlock; ++n) ws(dst + n, mid_sat((s64(rs(dst + n)) << 16) + s64(k[n]) * rs(src + n)));
    return mid_sat(g);
}
// The same from 80 samples at in (read as the mix proceeds).
JaudioDsp::s16 JaudioDsp::mix_samples(const s16* in, u16 dst, s16 gain, s32 delta) {
    if (gain == 0 && delta == 0) return gain;
#if defined(__aarch64__)
    // (dst << 16) + k * src stays inside 40 bits, so the saturated middle word is
    // dst + (k * src >> 16) saturated to 16 bits: eight samples at a time.
    if ((dst & 0xFFF) + kBlock <= 0x1000) {
        s16* out = reinterpret_cast<s16*>(&m_[dst & 0xFFF]);
        const auto mix8 = [&](int n, int16x4_t k_lo, int16x4_t k_hi) {
            const int16x8_t x = vld1q_s16(in + n);
            const int16x4_t lo = vshrn_n_s32(vmull_s16(vget_low_s16(x), k_lo), 16);
            const int16x4_t hi = vshrn_n_s32(vmull_s16(vget_high_s16(x), k_hi), 16);
            vst1q_s16(out + n, vqaddq_s16(vld1q_s16(out + n), vcombine_s16(lo, hi)));
        };
        if (delta == 0) {
            const int16x4_t k = vdup_n_s16(gain);
            for (int n = 0; n < kBlock; n += 8) mix8(n, k, k);
            return gain;
        }
        s16 k[kBlock];
        const s64 g = ramp(gain, delta, k);
        for (int n = 0; n < kBlock; n += 8) mix8(n, vld1_s16(k + n), vld1_s16(k + n + 4));
        return mid_sat(g);
    }
#endif
    s16 k[kBlock];
    const s64 g = ramp(gain, delta, k);
    for (int n = 0; n < kBlock; ++n) ws(dst + n, mid_sat((s64(rs(dst + n)) << 16) + s64(k[n]) * in[n]));
    return mid_sat(g);
}
// Q4.12 master level with saturation: mid_sat((x * level) << 4) is (x * level) >> 12
// clamped to 16 bits. The level is signed, unsigned in the later variants; either way
// the product fits 32 bits.
void JaudioDsp::master_gain(u16 bus) {
    u16* out = words(bus, kBlock);
    if (!out) {
        for (int n = 0; n < kBlock; ++n) ws(bus + n, mid_sat(wrap40((s64(rs(bus + n)) * master_gain_) << 4)));
        return;
    }
    const s32 level = master_gain_;
    for (int n = 0; n < kBlock; ++n)
        out[n] = static_cast<u16>(std::clamp<s32>((s32(s16(out[n])) * level) >> 12, -0x8000, 0x7FFF));
}
// In-place FIR: data[i] = sum c[k] * data[i + k]; doubled products, rounded, 16-bit mode.
// The coefficients go through scratch words, which only the FIR reads; the voice side
// of a split block (at most 8 taps) reads them in place, leaving the scratch to the buses.
// Each output reads only inputs at or after its own word, so the inputs are taken first;
// the sum wraps at 32 bits, which leaves the rounded middle word as it is.
void JaudioDsp::fir(u16 coefs, u16 data, int taps, bool scratch) {
    if (scratch) {
        copy_words(coefs, COEF_SCRATCH, taps);
        coefs = COEF_SCRATCH;
    }
    if (taps != 2 && taps != 4 && taps != 8) report("FIR with %u taps (coefficient wrap unverified)", taps);
    const u32 c0 = coefs & 0xFFF, d0 = data & 0xFFF;
    if (taps > 0x20 || ((c0 - d0) & 0xFFF) < kBlock || ((d0 - c0) & 0xFFF) < u32(taps)) {
        // The outputs overwrite coefficients.
        for (int i = 0; i < kBlock; ++i) {
            s64 p = 0;
            for (int k = 0; k < taps; ++k) p += 2 * s64(rs(coefs + k)) * rs(data + i + k);
            ws(data + i, mid(round_mid(p)));
        }
        return;
    }
    s16 c[0x20], x[kBlock + 0x20];
    load(coefs, taps, c);
    load(data, kBlock + taps, x);
    u32 p[kBlock] = {};
    for (int k = 0; k < taps; ++k)
        for (int i = 0; i < kBlock; ++i) p[i] += static_cast<u32>(s32(c[k]) * x[i + k]);
    if (u16* out = words(data, kBlock)) {
        for (int i = 0; i < kBlock; ++i) out[i] = add_rounded(0, p[i] << 1);
        return;
    }
    for (int i = 0; i < kBlock; ++i) m_[(data + i) & 0xFFF] = add_rounded(0, p[i] << 1);
}

// Biquad in place (later variants' fold-down): y[n] = 2 * (2 c0 x[n-1] + c1 x[n-2] +
// 2 c2 y[n-1] + c3 y[n-2] - c3 x[n]) / 65536, rounded, saturated; state {x1, x2, y1, y2}.
// The coefficients go through the FIR's scratch words.
void JaudioDsp::biquad(u16 coefs, u16 state, u16 data) {
    copy_words(coefs, COEF_SCRATCH, 4);
    const s64 c0 = rs(coefs), c1 = rs(coefs + 1), c2 = rs(coefs + 2), c3 = rs(coefs + 3);
    s64 x1 = rs(state), x2 = rs(state + 1), y1 = rs(state + 2), y2 = rs(state + 3);
    for (int n = 0; n < kBlock; ++n) {
        const s64 x = rs(data + n);
        const s64 p = 4 * c0 * x1 + 2 * c1 * x2 + 4 * c2 * y1 + 2 * c3 * y2 - 2 * c3 * x;
        const s16 y = mid_sat(round_mid(wrap40(p)));
        ws(data + n, y);
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
    }
    ws(state, s32(x1));
    ws(state + 1, s32(x2));
    ws(state + 2, s32(y1));
    ws(state + 3, s32(y2));
}

// ---- Effect lines --------------------------------------------------------------------------
// Each line: 16 parameter words (flags, ring length in blocks, ring address in main
// memory, two sends {bus, gain}, 8 FIR coefficients) and a work buffer of 8 history
// samples plus 80, 0x60 words apart from 0x0DC0. The ring block read here is written
// back with the voices' sends added at the end of the block.
void JaudioDsp::load_fx_line(int line) { copy_words(FX_PARAMS + line * 16, FX_LINE, 16); }
JaudioDsp::u32 JaudioDsp::fx_ring_address(int line) {
    return r32(FX_LINE + 2) + u32(s32(rs(FX_RING_INDEX + line)) * 0xA0);
}

void JaudioDsp::prepare_effects() {
    for (int line = 0; line < 4; ++line) {
        u16 work = static_cast<u16>(BUS_FX_0 + line * 0x60);
        load_fx_line(line);
        u16 flags = m_[FX_LINE];
        if (!flags) continue;
        if (galaxy_mix()) {
            dma_in(fx_ring_address(line), FX_SCRATCH, kBlock, DmaData::samples);
            add_scaled(FX_SCRATCH, work + 8, kBlock, kUnity);
        } else {
            copy_words(work + kBlock, work, 8);
            dma_in(fx_ring_address(line), work + 8, kBlock, DmaData::samples);
        }
        if (flags & 1) fir(FX_LINE + 8, work, 8);
        if (u16 bus = m_[FX_LINE + 4]) add_scaled(work, bus, kBlock, rs(FX_LINE + 5));
        if (u16 bus = m_[FX_LINE + 6]) add_scaled(work, bus, kBlock, rs(FX_LINE + 7));
        if (flags & 2) fir(FX_LINE + 8, work, 8);
    }
    if (early()) return;
    const u16 rear_left = galaxy_mix() ? BUS_REAR_LEFT_FX_GALAXY : BUS_REAR_LEFT_FX;
    const u16 rear_right = galaxy_mix() ? BUS_REAR_RIGHT_FX_GALAXY : BUS_REAR_RIGHT_FX;
    if (!four_channel()) {
        add_scaled(rear_left, BUS_FRONT_LEFT_FX, kBlock, kUnity);
        add_scaled(rear_left, BUS_FRONT_RIGHT_FX, kBlock, kRearCross);
        add_scaled(rear_right + 40, BUS_FRONT_LEFT_FX, 40, kRearCross);
        add_scaled(rear_right + 40, BUS_FRONT_RIGHT_FX, 40, kUnity);
    }
    for (int n = 0; n < kBlock; ++n) m_[rear_left + n] = m_[rear_right + n] = 0;
}

void JaudioDsp::finish_effects() {
    if (!early() && !four_channel()) {
        const u16 rear_right = galaxy_mix() ? BUS_REAR_RIGHT_FX_GALAXY : BUS_REAR_RIGHT_FX;
        add_scaled(rear_right, BUS_FRONT_LEFT_FX + 40, 40, kRearCross);
        add_scaled(rear_right, BUS_FRONT_RIGHT_FX + 40, 40, kUnity);
    }
    for (int line = 0; line < 4; ++line) {
        u16 work = static_cast<u16>(BUS_FX_0 + line * 0x60);
        load_fx_line(line);
        if (!m_[FX_LINE]) continue;
        u32 address = fx_ring_address(line);
        u16 next = static_cast<u16>(m_[FX_RING_INDEX + line] + 1);
        if (s32(next) >= s32(rs(FX_LINE + 1))) next = 0;
        m_[FX_RING_INDEX + line] = next;
        dma_out(address, work, kBlock, DmaData::samples);
    }
}

// Patterns 2 and 3 evolve once per block (sources 0x0B and 0x0C read them). This
// follows the microcode's register flow: both accumulators enter with only their middle
// words loaded in 16-bit mode. Sunshine clears them just before; the early microcode
// leaves earlier values in their high and low parts, taken here as cleared.
void JaudioDsp::update_patterns() {
    s16 a = rs(PATTERN_2 + 62), b = rs(PATTERN_2 + 63);
    u16 rd = PATTERN_2, wr = PATTERN_2;
    s64 p = s64(a) * b;
    s64 acc0 = s64(m_[rd++]) << 16;
    s64 acc1 = acc0;
    s16 ax0h = b;
    for (int i = 0; i < 32; ++i) {
        acc0 = wrap40(-acc0);
        acc0 = wrap40(acc0 + p);
        p = s64(mid(acc1)) * ax0h;
        ax0h = rs(rd++);
        ws(wr++, mid(acc0));
        acc1 = s64(ax0h) << 16;
        acc1 = wrap40(acc1 + p);
        p = s64(mid(acc0)) * ax0h;
        ax0h = rs(rd++);
        acc1 = wrap40(acc1 << 1);
        ws(wr++, mid(acc1));
        acc0 = s64(ax0h) << 16;
    }
    // Pattern 3: a ramp whose slope and direction come from its last two words.
    s16 h = rs(PATTERN_3 + 62), l = rs(PATTERN_3 + 63);
    acc1 = wrap40(static_cast<s64>((static_cast<u64>(acc1) & ~u64(0xFFFF0000)) | (u64(u16(l)) << 16)));
    p = s64(l) * h;
    acc0 = wrap40(round_mid(p) + (s64(h) << 16));
    s16 step = static_cast<s16>((u16(mid(acc0)) & 0x1FF) | 0x2000);
    if (acc1 > 0) step = static_cast<s16>(-step);
    acc1 = wrap40(acc1 + (s64(step) << 16));
    for (int i = 0; i < 64; ++i) {
        ws(PATTERN_3 + i, mid(acc1));
        acc1 = wrap40(acc1 + (s64(step) << 16));
    }
}

// Modulated delay: the bus is written into a 160-sample ring in alternating halves and
// read back at a step of 1 +- 1/128 that flips when the read point nears the write
// point (thresholds 0x30 and 0x10), then added to both fronts at half level. The ring
// ends on a 256-word boundary, where the DSP's address wrap takes the read point back.
void JaudioDsp::init_modulated_delay() {
    m_[MD_DIRECTION] = 0xFFFF;
    m_[MD_WRITE] = 0;
    m_[MD_FRACTION] = 0;
    m_[MD_STEP_DELTA] = 0x100;
    m_[MD_STEP] = static_cast<u16>(0x8000 - 0x100);
    m_[MD_THRESHOLD_0] = 0x30;
    m_[MD_THRESHOLD_1] = 0x10;
    m_[MD_READ] = 0x96;
}
// The DSP's address step with wrap register 0x9F, for a forward step.
static u16 wrap_ring(u16 at, u32 step) {
    u32 next = at + step;
    if (((next ^ at ^ step) & 0x13E) > 0x9F) next -= 0xA0;
    return static_cast<u16>(next);
}
void JaudioDsp::modulated_delay() {
    u16 bus = early() ? SCRATCH_B00 : SCRATCH_A00, ring = static_cast<u16>(bus + 0x60);
    u16 write = m_[MD_WRITE];
    m_[MD_WRITE] = write ? 0 : 0x50;
    copy_words(bus, ring + write, kBlock);
    u16 read = m_[MD_READ];
    s32 gap = 0xA0 - s32(read);
    if (gap >= 0x50) gap -= 0x50;
    s16 direction = rs(MD_DIRECTION);
    if (direction < 0 ? s32(rs(MD_THRESHOLD_0)) - gap <= 0 : gap - s32(rs(MD_THRESHOLD_1)) <= 0) {
        m_[MD_STEP] = static_cast<u16>(direction < 0 ? 0x8000 + m_[MD_STEP_DELTA] : 0x8000 - m_[MD_STEP_DELTA]);
        ws(MD_DIRECTION, -direction);
    }
    u32 step = u32(m_[MD_STEP]) << 1, frac = m_[MD_FRACTION];
    u16 at = static_cast<u16>(ring + read);
    for (int n = 0; n < kBlock; ++n) {
        s16 x = rs(at);
        frac += step;
        at = wrap_ring(at, frac >> 16);
        frac &= 0xFFFF;
        ws(bus + n, x);
    }
    // The read point is stored as (address - ring) : fraction minus the doubled step's low
    // word, which the accumulator still holds, so each block resumes slightly behind.
    const u32 next = ((u32(u16(at - ring)) << 16) | frac) - (step & 0xFFFF);
    m_[MD_READ] = static_cast<u16>(next >> 16);
    m_[MD_FRACTION] = static_cast<u16>(next);
    add_scaled(bus, BUS_FRONT_RIGHT, kBlock, 0x3FFF);
    add_scaled(bus, BUS_FRONT_LEFT, kBlock, 0x3FFF);
}

// ---- Voices --------------------------------------------------------------------------------
void JaudioDsp::render_voice(u32 address, bool whole) {
    if (!whole) {
        dma_in(address, VOICE, 2, DmaData::voice);
        if (!m_[V_ENABLED] || m_[V_DONE]) return;
    }
    dma_in(address, VOICE, 0xC0, DmaData::voice);
    if (!m_[V_ENABLED] || m_[V_DONE]) return;
    voice_out_ = kNone;
    if (job_ && !separable_voice()) undefer();
    if (pending_ && !writes_voice_out()) materialize();
    if (verbosity_ > 2 && m_[V_RESET])
        logf(host_,
            "DSP: JAudio voice %08x start: type %02x pitch %04x base %08x end %08x loop %d/%08x filter %02x "
            "dist %04x mixer %s sends %04x:%04x %04x:%04x %04x:%04x delays %u: %04x %04x %04x iir %04x %04x %04x %04x",
            address, m_[V_TYPE], m_[V_PITCH], r32(V_BASE), r32(V_END), m_[V_LOOP], r32(V_LOOP_START), m_[V_FILTER],
            m_[V_DIST_COEF], (!early() && m_[V_AUTO_MIXER]) ? "auto" : "sends", m_[V_SENDS], m_[V_SENDS + 1],
            m_[V_SENDS + 4], m_[V_SENDS + 5], m_[V_SENDS + 8], m_[V_SENDS + 9], m_[V_DELAY_COUNT], m_[V_SENDS + 3],
            m_[V_SENDS + 7], m_[V_SENDS + 11], m_[V_IIR_COEFS], m_[V_IIR_COEFS + 1], m_[V_IIR_COEFS + 2],
            m_[V_IIR_COEFS + 3]);
    m_[SAVED_HELD_SAMPLE] = m_[V_HELD];
    if (m_[V_PAUSED]) {
        for (int n = 0; n < kBlock; ++n) m_[VOICE_OUT + n] = m_[V_HELD];
    } else {
        u16 type = m_[V_TYPE];
        u16 needed = static_cast<u16>((u32(m_[V_PHASE]) + 80u * m_[V_PITCH]) >> 12);
        ar3_ = RAW;
        bool afc = type == SOURCE_AFC_HQ || (afc_checks() && type == SOURCE_AFC_LQ);
        bool pcm = type == SOURCE_PCM8_ARAM || (!early() && type == SOURCE_PCM16_ARAM);
        if (afc && later()) {
            afc_later(needed);
            resample_voice();
        } else if (afc) {
            if (type == SOURCE_AFC_LQ || (m_[V_LOOP] && ((m_[V_LOOP_START + 1] | m_[V_END + 1]) & 0xF)))
                afc_buffered(needed);
            else
                afc_aligned(needed);
            resample_voice();
        } else if (pcm) {
            pcm_aram(needed, type == SOURCE_PCM16_ARAM);
            resample_voice();
        } else if (type == SOURCE_PCM16_MRAM_DIRECT) {
            ar3_ = VOICE_OUT;
            pcm_mram(kBlock);
        } else if (type == SOURCE_PCM16_MRAM_RESAMPLED) {
            pcm_mram(needed);
            resample_voice();
        } else {
            generate(type);
        }
    }
    pending_ = voice_out_ != kNone;
    filter_voice();
    if (early()) {
        mix_sends();
    } else {
        if (!later()) m_[V_AUTO_MIXER_COPY] = m_[V_AUTO_MIXER];
        if (m_[V_AUTO_MIXER]) mix_positional();
        else mix_sends();
    }
    if (!m_[V_PAUSED]) m_[V_RESET] = 0;
    dma_out(address, VOICE, 0x80, DmaData::voice);
}

void JaudioDsp::zero_fill(int count) {
    for (int n = 0; n < count; ++n) ws(ar3_++, 0);
    m_[V_DONE] = 1;
}
void JaudioDsp::copy_run(u32 from, int count) {
    for (int n = 0; n < count; ++n) m_[ar3_++ & 0xFFF] = m_[(from + n) & 0xFFF];
}

// AFC: 16-sample blocks of 9 bytes (4-bit residuals) or 5 bytes (2-bit), a header byte
// of scale and predictor index into the 16 coefficient pairs. Each sample uses the
// previous accumulator's middle word as the processor holds it and the one before as
// it was stored (saturated).
void JaudioDsp::decode_afc(u32 dst) {
    u8 header = accel8();
    int shift = 17 - (header >> 4);
    const s64 c1 = rs(AFC_COEFS + (header & 15) * 2), c2 = rs(AFC_COEFS + (header & 15) * 2 + 1);
    s16 residual[16];
    if (m_[V_TYPE] == SOURCE_AFC_LQ && afc_checks()) {
        for (int b = 0; b < 4; ++b) {
            u8 x = accel8();
            for (int j = 0; j < 4; ++j) residual[b * 4 + j] = static_cast<s16>(((x << (2 * j)) & 0xC0) << 8);
        }
    } else {
        for (int b = 0; b < 8; ++b) {
            u8 x = accel8();
            residual[b * 2] = static_cast<s16>((x & 0xF0) << 8);
            residual[b * 2 + 1] = static_cast<s16>((x & 0x0F) << 12);
        }
    }
    // The sum stays inside 34 bits, so the 40-bit accumulator never wraps: its saturated
    // middle word after << 5 is sum >> 11 clamped, and the middle word sum >> 11 truncated.
    s64 last_raw = rs(V_AFC_NEWER), last = last_raw, before = rs(V_AFC_OLDER);
    u16 out[16];
    for (int k = 0; k < 16; ++k) {
        const s64 sum = ((s64(residual[k]) << 16) >> shift) + c1 * last_raw + c2 * before;
        const s64 v = sum >> 11;
        const s16 sample = static_cast<s16>(std::clamp<s64>(v, -0x8000, 0x7FFF));
        out[k] = static_cast<u16>(sample);
        before = last;
        last = sample;
        last_raw = static_cast<s16>(v);
    }
    if (u16* to = words(static_cast<u16>(dst), 16)) std::memcpy(to, out, sizeof out);
    else
        for (int k = 0; k < 16; ++k) m_[(dst + k) & 0xFFF] = out[k];
}

// General AFC reader (5-byte sources, and 9-byte ones with unaligned loops): the
// position in samples is authoritative and blocks decode into the voice's 16-sample
// buffer, from which runs are copied out.
void JaudioDsp::compute_afc_position() {
    u32 pos = r32(V_POSITION);
    u32 block = static_cast<u32>(s32(pos) >> 4);
    w32(V_BLOCK, block);
    u16 type = m_[V_TYPE];
    s64 offset = s64(s16(block >> 16)) * type * 65536 + s64(u16(block)) * type;
    w32(V_ARAM, static_cast<u32>(offset + s32(r32(V_BASE))));
    m_[V_AFC_INDEX] = pos & 0xF;
    w32(V_REMAINING, r32(V_END) - pos);
}
void JaudioDsp::decode_afc_buffered() {
    if (!configured_) {
        configured_ = true;
        accel_ = r32(V_ARAM);
    }
    decode_afc(V_AFC_DECODED);
}
void JaudioDsp::afc_silence() {
    for (int k = 0; k < 16; ++k) m_[V_AFC_DECODED + k] = 0;
    m_[V_DONE] = 1;
    m_[V_AFC_COUNT] = 16;
    m_[V_AFC_INDEX] = 0;
}
void JaudioDsp::afc_block_boundary() {
    if (afc_checks() && m_[V_DONE]) return afc_silence();
    u32 end = r32(V_END);
    if (s64(end >> 4) - s32(r32(V_BLOCK)) != 0) {
        decode_afc_buffered();
        m_[V_AFC_COUNT] = 16;
        m_[V_AFC_INDEX] = 0;
        return;
    }
    if (s64(r32(V_POSITION)) - s32(end) < 0) {   // last, partial block
        decode_afc_buffered();
        m_[V_AFC_COUNT] = m_[V_REMAINING + 1];
        m_[V_AFC_INDEX] = 0;
        return;
    }
    if (afc_checks() && !m_[V_LOOP]) return afc_silence();
    w32(V_POSITION, r32(V_LOOP_START));
    m_[V_AFC_COUNT] = 16;
    compute_afc_position();
    m_[V_AFC_NEWER] = m_[V_LOOP_NEWER];
    m_[V_AFC_OLDER] = m_[V_LOOP_OLDER];
    configured_ = false;
    decode_afc_buffered();
}
// Copies decoded samples from the buffer index on and advances the position.
void JaudioDsp::copy_afc_retained(int& n, bool bounded) {
    u16 index = m_[V_AFC_INDEX];
    int k = u16(m_[V_AFC_COUNT] - index);
    if (bounded && k >= n) k = n;
    copy_run(V_AFC_DECODED + index, k);
    w32(V_POSITION, r32(V_POSITION) + u32(k));
    n -= k;
}
void JaudioDsp::afc_buffered(int n) {
    compute_afc_position();
    configured_ = false;
    for (int guard = 0; guard < 4096; ++guard) {
        if (r32(V_REMAINING) == 0) {
            afc_block_boundary();
            if (m_[V_AFC_INDEX] == 0) {
                copy_afc_retained(n, true);
                if (n <= 0) return;
                compute_afc_position();
            }
        }
        if (s64(r32(V_REMAINING)) - n < 0) {
            if (m_[V_AFC_INDEX] == 0) {
                afc_block_boundary();
                if (afc_checks() && m_[V_DONE]) {
                    for (int k = 0; k < n; ++k) ws(ar3_++, 0);
                    return;
                }
            }
            copy_afc_retained(n, false);
            if (n <= 0) return report("AFC reader overran its count", 0);
            compute_afc_position();
            continue;
        }
        for (; guard < 4096; ++guard) {
            if (m_[V_AFC_INDEX] == 0) afc_block_boundary();
            copy_afc_retained(n, true);
            if (n <= 0) return;
            compute_afc_position();
        }
    }
    report("AFC reader made no progress", 0);
}

// Aligned 9-byte AFC: decodes whole blocks straight into the raw buffer and counts
// blocks to the end; the position only moves on reset and loop.
void JaudioDsp::compute_afc_hq_position() {
    u32 pos = r32(V_POSITION);
    s64 diff = s64(r32(V_END)) - s32(pos);
    w32(V_REMAINING, static_cast<u32>(diff >> 4));
    u32 block = (pos >> 4) | (diff < 0 ? 0xF0000000u : 0);
    u16 type = m_[V_TYPE];
    s64 offset = s64(s16(block >> 16)) * type * 65536 + s64(s16(block)) * type;
    w32(V_ARAM, static_cast<u32>(offset + s32(r32(V_BASE))));
    m_[V_END_REACHED] = 0;
    m_[V_AFC_INDEX] = 0;
}
void JaudioDsp::afc_aligned(int n) {
    if (m_[V_DONE]) return zero_fill(n);
    if (m_[V_RESET]) {
        w32(V_POSITION, 0);
        m_[V_AFC_OLDER] = m_[V_AFC_NEWER] = 0;
        compute_afc_hq_position();
    }
    if (u16 index = m_[V_AFC_INDEX]) {
        int available = 16 - index;
        copy_run(V_AFC_DECODED + index, available);
        if (n < available) {
            m_[V_AFC_INDEX] = static_cast<u16>(index + n);
            return;
        }
        if (n == available) {
            m_[V_AFC_INDEX] = 0;
            return;
        }
        n -= available;
    }
    bool at_end = m_[V_END_REACHED] != 0;
    for (int guard = 0; guard < 4096; ++guard) {
        if (at_end) {
            m_[V_END_REACHED] = 0;
            if (!m_[V_LOOP]) return zero_fill(n);
            w32(V_POSITION, r32(V_LOOP_START));
            compute_afc_hq_position();
            m_[V_AFC_NEWER] = m_[V_LOOP_NEWER];
            m_[V_AFC_OLDER] = m_[V_LOOP_OLDER];
        }
        accel_ = r32(V_ARAM);
        u32 consumed = 0;
        for (;;) {
            decode_afc(ar3_);
            m_[V_AFC_OLDER] = m_[(ar3_ + 14) & 0xFFF];
            m_[V_AFC_NEWER] = m_[(ar3_ + 15) & 0xFFF];
            ar3_ += 16;
            consumed += m_[V_TYPE];
            u32 remaining = r32(V_REMAINING) - 1;
            if (remaining == 0) m_[V_END_REACHED] = 1;
            w32(V_REMAINING, remaining);
            if (n > 16) {
                n -= 16;
                if (m_[V_END_REACHED]) break;
                continue;
            }
            m_[V_AFC_INDEX] = static_cast<u16>(n == 16 ? 0 : n);
            copy_words(ar3_ - 16, V_AFC_DECODED, 16);
            w32(V_ARAM, r32(V_ARAM) + u16(consumed));
            return;
        }
        at_end = true;
    }
    report("AFC reader made no progress", 0);
}

// Later variants' AFC reader, both formats: whole blocks decode straight into the raw
// buffer; the samples of a block's tail not yet used wait in the voice's 16-sample buffer
// (count at 0x432). The remaining length (0x43A) counts samples to the end; a loop restarts
// at its block, decoded into the buffer, from the loop's history.
void JaudioDsp::decode_afc_blocks(u16 count) {
    accel_ = r32(V_ARAM);
    if (galaxy() && count) {
        // The microcode DMAs each block's 32-byte-aligned 0x40 bytes from the sample base and
        // unpacks them to 0x0B00 (dead scratch); one access covers those DMAs. The blocks'
        // own bytes suffice where the DMAs would leave RAM.
        const u32 base = r32(SAMPLE_BASE), last = accel_ + u32(count - 1) * m_[V_TYPE];
        window_start_ = accel_ & ~0x1Fu;
        window_size_ = (last & ~0x1Fu) + 0x40 - window_start_;
        window_ = host_.main_memory(base + window_start_, window_size_);
        if (!window_) {
            window_start_ = accel_;
            window_size_ = last + m_[V_TYPE] - accel_;
            window_ = host_.main_memory(base + window_start_, window_size_);
        }
        if (!window_) {
            report("sample DMA from %08x outside RAM", base + window_start_);
            window_size_ = 0;
        }
    }
    w32(V_ARAM, r32(V_ARAM) + u32(s32(s16(count)) * rs(V_TYPE)));
    for (u32 b = 0; b < count; ++b) {
        decode_afc(ar3_);
        m_[V_AFC_NEWER] = m_[(ar3_ + 15) & 0xFFF];
        m_[V_AFC_OLDER] = m_[(ar3_ + 14) & 0xFFF];
        ar3_ += 16;
    }
}
void JaudioDsp::copy_afc_buffered() {
    const s16 buffered = rs(V_AFC_COUNT);
    if (!buffered) return;
    const u16 count = u16(buffered) < 2 ? 1 : u16(buffered);
    copy_run(V_AFC_DECODED + 16 - buffered, count);
}
void JaudioDsp::afc_later(u16 n) {
    s64 want = s64(n) << 16;
    if (m_[V_RESET]) {
        ++m_[AFC_RESETS];
        m_[V_AFC_COUNT] = m_[V_AFC_OLDER] = m_[V_AFC_NEWER] = 0;
        w32(V_REMAINING, r32(V_END));
        w32(V_ARAM, r32(V_BASE));
    }
    const auto silence = [&] {
        for (u16 i = 0, c = u16(mid(want)); i < c; ++i) ws(ar3_++, 0);
    };
    if (m_[V_DONE]) return silence();
    for (int guard = 0; guard < 4096; ++guard) {
        const s16 buffered = rs(V_AFC_COUNT);
        if (want <= (s64(buffered) << 16)) {
            copy_afc_buffered();
            ws(V_AFC_COUNT, mid((s64(u16(buffered)) << 16) - want));
            return;
        }
        want = wrap40(want - (s64(buffered) << 16));
        copy_afc_buffered();
        if (m_[V_REMAINING] == 0 && (s64(m_[V_REMAINING + 1]) << 16) < want) {
            // The rest of the sound, then the loop or silence.
            const s64 rest = s64(m_[V_REMAINING + 1]) << 16;
            if (rest) {
                want = wrap40(want - rest);
                const u16 count = u16((u64(wrap40(rest + (s64(15) << 16))) & 0xFFFFFFFFFFull) >> 20);
                const u16 at = ar3_;
                decode_afc_blocks(count);
                ar3_ = u16(at + rs(V_REMAINING + 1));
            }
            if (!m_[V_LOOP]) {
                m_[V_DONE] = 1;
                return silence();
            }
            const s64 block = s64(s32(r32(V_LOOP_START))) >> 4;
            const s64 type = rs(V_TYPE);
            s64 address = wrap40(s64(s16(u16(u64(block) >> 16))) * type * 65536);
            address = wrap40(address + s64(u16(block)) * type);
            address = wrap40(address + s32(r32(V_BASE)));
            w32(V_ARAM, u32(address));
            m_[V_AFC_NEWER] = m_[V_LOOP_NEWER];
            m_[V_AFC_OLDER] = m_[V_LOOP_OLDER];
            const u16 at = ar3_;
            ar3_ = V_AFC_DECODED;
            decode_afc_blocks(1);
            ar3_ = at;
            m_[V_AFC_COUNT] = u16(16 - (m_[V_LOOP_START + 1] & 15));
            w32(V_REMAINING, u32(s64(s32(r32(V_END))) - s32(r32(V_LOOP_START)) - m_[V_AFC_COUNT]));
            continue;
        }
        const u16 blocks = u16((u64(wrap40((s64(u16(mid(want))) << 16) + (s64(15) << 16))) & 0xFFFFFFFFFFull) >> 20);
        const u16 samples = u16(blocks << 4);
        const s64 remaining = s64(r32(V_REMAINING)) - samples;
        if (remaining >= 0) {
            w32(V_REMAINING, u32(remaining));
            ws(V_AFC_COUNT, mid((s64(samples) << 16) - want));
        } else {
            ws(V_AFC_COUNT, mid((s64(m_[V_REMAINING + 1]) << 16) - want));
            w32(V_REMAINING, 0);
        }
        decode_afc_blocks(blocks);
        if (const u16 left = m_[V_AFC_COUNT]) {
            copy_words(ar3_ - 16, V_AFC_DECODED, 16);
            // At the end the history is the samples before the ones kept.
            if (r32(V_REMAINING) == 0 && rs(V_END + 1) != 0) {
                u16 from = u16(V_AFC_DECODED + ((m_[V_END + 1] + 15) & 15)), to = V_AFC_NEWER;
                for (u16 i = 0; i < left; ++i) ws(to--, rs(from--));
            }
        }
        return;
    }
    report("AFC reader made no progress", 0);
}

// PCM8 and PCM16 in ARAM: remaining length and ARAM address advance; the position only
// moves on reset and loop.
void JaudioDsp::compute_pcm_position(bool wide) {
    u32 pos = r32(V_POSITION);
    w32(V_REMAINING, r32(V_END) - pos);
    w32(V_ARAM, r32(V_BASE) + (wide ? pos * 2 : pos));
    m_[V_END_REACHED] = 0;
}
void JaudioDsp::read_pcm(int count, bool wide) {
    if (galaxy()) return read_pcm_main(count, wide);
    for (int k = 0; k < count; ++k) ws(ar3_++, wide ? accel16() : static_cast<s16>(accel8() << 8));
}
// Galaxy: the DMAs and unpacking as the microcode does them, so their data memory writes land
// where the microcode's do (a long PCM16 read reaches the buses above the raw buffer).
void JaudioDsp::read_pcm_main(int count, bool wide) {
    const u32 address = r32(V_ARAM), source = r32(SAMPLE_BASE) + (address & ~0x1Fu);
    const u16 offset = address & 0x1F;
    if (wide) {
        const u16 buffer = (ar3_ + 0x3F) & 0xFFF0;
        dma_in(source, buffer, (u32(count) + 0x1F) & 0xFFF0, DmaData::samples);
        copy_run(buffer + (offset >> 1), count);
        return;
    }
    if (!count) return;
    dma_in(source, PCM8_SCRATCH, ((u32(count) + 0x3F) & ~0x1Fu) / 2, DmaData::samples);
    u16 at = PCM8_SCRATCH + (offset >> 1);
    if (offset & 1) {
        ws(ar3_++, m_[at++ & 0xFFF] << 8);
        --count;
    }
    for (int k = 0; k < count / 2; ++k) {
        ws(ar3_++, m_[at & 0xFFF] & 0xFF00);
        ws(ar3_++, m_[at++ & 0xFFF] << 8);
    }
    if (count & 1) ws(ar3_++, m_[at & 0xFFF] & 0xFF00);
}
void JaudioDsp::pcm_aram(int n, bool wide) {
    if (m_[V_DONE]) return zero_fill(n);
    if (m_[V_RESET]) {
        // The later microcode keeps the start position the CPU set.
        if (!later()) w32(V_POSITION, 0);
        compute_pcm_position(wide);
    }
    bool at_end = m_[V_END_REACHED] != 0;
    for (int guard = 0; guard < 4096; ++guard) {
        if (at_end) {
            m_[V_END_REACHED] = 0;
            if (!m_[V_LOOP]) return zero_fill(n);
            w32(V_POSITION, r32(V_LOOP_START));
            compute_pcm_position(wide);
        }
        accel_ = r32(V_ARAM);
        if (wide) accel_ &= ~1u;
        u32 remaining = r32(V_REMAINING);
        // Sunshine's microcode compares with $ac1.l still holding the accelerator setup's $ar0,
        // so a block that takes exactly the remaining samples also takes the end path.
        const s32 left = s32(remaining & 0xFFFF) - n;
        if ((remaining >> 16) == 0 && (variant_ == Variant::Jasystem ? left <= 0 : left < 0)) {
            int k = remaining & 0xFFFF;
            read_pcm(k, wide);
            n -= k;
            m_[V_END_REACHED] = 1;
            at_end = true;
            continue;
        }
        read_pcm(n, wide);
        remaining -= u32(n);
        if (remaining == 0) m_[V_END_REACHED] = 1;
        w32(V_REMAINING, remaining);
        w32(V_ARAM, r32(V_ARAM) + u32(wide ? 2 * n : n));
        return;
    }
    report("PCM reader made no progress", 0);
}

// PCM16 in main memory (CPU-decoded streams): a ring of END.high samples from BASE;
// the high word of the position is the index into it. At the ring's end the reader
// continues from the loop address.
void JaudioDsp::mram_samples(u16 count) {
    if (!count) return;
    u16 scratch = early() ? SCRATCH_A00 : SCRATCH_B00;
    u16 index = m_[V_POSITION];
    u16 odd = index & 1;
    dma_in(r32(V_BASE) + u32(index) * 2 - 2u * odd, scratch, u32(count) + 2, DmaData::samples);
    m_[V_POSITION] = static_cast<u16>(index + count);
    copy_run(scratch + odd, count);
}
void JaudioDsp::pcm_mram(int n) {
    u32 remaining = r32(V_REMAINING);
    // In the later microcode, a block that takes the last samples already ends the stream.
    if (later() ? s64(remaining) - n <= 0 : s64(remaining) - n < 0) {
        u16 k = static_cast<u16>(remaining);
        mram_samples(k);
        s16 last = rs(ar3_ - 1);
        for (int i = 0; i < u16(n - k); ++i) ws(ar3_++, last);
        m_[V_DONE] = 1;
        m_[V_REMAINING + 1] = 0;
        return;
    }
    w32(V_REMAINING, remaining - u32(n));
    s32 to_wrap = s32(m_[V_END]) - s32(m_[V_POSITION]);
    m_[V_BLOCK] = static_cast<u16>(to_wrap);
    if (to_wrap - n >= 0) return mram_samples(static_cast<u16>(n));
    mram_samples(static_cast<u16>(to_wrap));
    u16 rest = static_cast<u16>(n - rs(V_BLOCK));
    m_[V_POSITION] = 0;
    w32(V_BASE, r32(V_LOOP_START));
    mram_samples(rest);
}

// Oscillators and table patterns write 80 samples directly; the phase is 16-bit.
void JaudioDsp::generate(u16 type) {
    u16 pitch = m_[V_PITCH];
    u16 phase = m_[V_PHASE];
    u16 out = VOICE_OUT;
    switch (type & 0x3F) {
    case 0x00:
    case 0x02: {   // square; 0x02 adds the 0x0CA0 bus to the step and clears it
        u32 acc = u32(phase) << 1;
        for (int n = 0; n < kBlock; ++n) {
            ws(out + n, ((acc >> 16) & 1) ? 0x4000 : -0x4000);
            u32 step = pitch;
            if ((type & 0x3F) == 0x02) {
                step = (m_[BUS_REAR_RIGHT + n] + u32(pitch)) & 0xFFFF;
                m_[BUS_REAR_RIGHT + n] = 0;
            }
            acc += step;
        }
        phase = static_cast<u16>(acc >> 1);
        break;
    }
    case 0x03: {   // quarter-duty square
        u32 acc = u32(phase) << 2;
        for (int n = 0; n < kBlock; ++n) {
            ws(out + n, ((acc >> 16) & 3) == 3 ? 0x4000 : -0x4000);
            acc += u32(pitch) << 1;
        }
        phase = static_cast<u16>(acc >> 2);
        break;
    }
    case 0x01:   // saw: the phase itself
        for (int n = 0; n < kBlock; ++n) {
            m_[out + n] = phase;
            phase = static_cast<u16>(phase + (pitch >> 1));
        }
        break;
    case 0x06:   // constant: the pitch word
        for (int n = 0; n < kBlock; ++n) m_[out + n] = pitch;
        break;
    case 0x04: phase = pattern(PATTERN_1, phase, pitch, false); break;
    case 0x07: phase = pattern(PATTERN_0, phase, pitch, false); break;
    case 0x0A: phase = pattern(PATTERN_0, phase, pitch, true); break;
    case 0x0B: phase = pattern(PATTERN_2, phase, pitch, false); break;
    case 0x0C: phase = pattern(PATTERN_3, phase, pitch, false); break;
    case 0x05: case 0x08: case 0x09: case 0x0D: case 0x0E: case 0x0F: case 0x10:
        break;
    default:
        report("source type %04x not modelled", type);
        break;
    }
    m_[V_PHASE] = phase;
}
// 64-entry table stepped by a 6.16 phase (6.10 when stored); the modulated form adds
// pitch * bus 0x0CA0 / 1024 per sample.
JaudioDsp::u16 JaudioDsp::pattern(u16 table, u16 phase, u16 pitch, bool modulated) {
    u32 index = (phase >> 10) & 63;
    s64 frac = u16(phase << 6);
    s64 step = s64(pitch) << 5;
    for (int n = 0; n < kBlock; ++n) {
        s16 value = rs(table + index);
        s64 sum = frac;
        if (modulated) sum = ((frac << 10) + s64(s16(pitch)) * rs(BUS_REAR_RIGHT + n)) >> 10;
        sum += step;
        index = (index + u32(sum >> 16)) & 63;
        frac = sum & 0xFFFF;
        ws(VOICE_OUT + n, value);
    }
    return static_cast<u16>((index << 10) | (u16(frac) >> 6));
}

// 64-phase 4-tap interpolation of the raw buffer into 80 samples, four history samples
// prepended; at a step of 4.0 or more the oldest tap is taken unfiltered.
void JaudioDsp::resample() {
    copy_words(V_RESAMPLE_HISTORY, RAW - 4, 4);
    const u16 phase = m_[V_PHASE], pitch = m_[V_PITCH];
    const s16 last = interpolate(reinterpret_cast<const s16*>(&m_[RESAMPLE_COEFS]),
                                 reinterpret_cast<const s16*>(&m_[RAW - 4]), phase, pitch, 0, kBlock,
                                 reinterpret_cast<s16*>(&m_[VOICE_OUT]));
    end_resample(phase, pitch, last);
}
// Samples from..to of that interpolation; raw starts with the history. Returns the last
// one's accumulator middle word (unsaturated). From RAW - 4, the taps end below 0xA90
// (1295 samples at most), so data memory never wraps.
JaudioDsp::s16 JaudioDsp::interpolate(const s16* coefs, const s16* raw, u16 phase, u16 pitch, int from, int to,
                                      s16* out) {
    const u32 step = u32(pitch) << 4;
    u32 pos = u32(u16(phase << 4)) + step * u32(from);
    s16 last = 0;
    if ((pitch >> 12) >= 4) {
        for (int n = from; n < to; ++n) {
            last = raw[pos >> 16];
            out[n] = last;
            pos += step;
        }
        return last;
    }
    int n = from;
#if defined(__aarch64__)
    // Four samples at a time: each one's four products summed in 64 bits, doubled, rounded to
    // the high part and saturated to 16 bits, as the scalar loop below does.
    const int64x2_t round_base = vdupq_n_s64(0x7FFF), bit = vdupq_n_s64(1);
    const auto taps = [&] {
        const int32x4_t p = vmull_s16(vld1_s16(coefs + ((pos >> 10) & 63) * 4), vld1_s16(raw + (pos >> 16)));
        pos += step;
        return vpaddlq_s32(p);
    };
    const auto high = [&](int64x2_t sum) {
        const int64x2_t p = vshlq_n_s64(sum, 1);
        return vmovn_s64(vshrq_n_s64(vaddq_s64(p, vaddq_s64(round_base, vandq_s64(vshrq_n_s64(p, 16), bit))), 16));
    };
    for (; n + 4 <= to; n += 4) {
        const int64x2_t s0 = taps(), s1 = taps(), s2 = taps(), s3 = taps();
        const int32x4_t words = vcombine_s32(high(vpaddq_s64(s0, s1)), high(vpaddq_s64(s2, s3)));
        vst1_s16(out + n, vqmovn_s32(words));
        last = static_cast<s16>(vgetq_lane_s32(words, 3));
    }
#endif
    for (; n < to; ++n) {
        const s16* c = coefs + ((pos >> 10) & 63) * 4;
        const s16* x = raw + (pos >> 16);
        s64 p = 0;
        for (int t = 0; t < 4; ++t) p += 2 * s64(c[t]) * x[t];
        const s64 acc = round_mid(p);
        out[n] = mid_sat(acc);
        last = mid(acc);
        pos += step;
    }
    return last;
}
// Held sample, phase and history after the block.
void JaudioDsp::end_resample(u16 phase, u16 pitch, s16 last) {
    const u32 pos = u32(u16(phase << 4)) + (u32(pitch) << 4) * kBlock;
    ws(V_HELD, last);
    m_[V_PHASE] = static_cast<u16>((pos & 0xFFFF) >> 4);
    copy_words(RAW - 4 + (pos >> 16), V_RESAMPLE_HISTORY, 4);
}

// A split block resamples on the DSP thread when the voice has no filter: here only the
// samples the voice block keeps (the held sample and the delay history), and a copy of
// the raw buffer goes with the job. The other output words stay unwritten until a voice
// that reads them without writing them (materialize).
void JaudioDsp::resample_voice() {
    // The early resampler leaves each sample's coefficient-row offset in 0x0C00-0x0C4F.
    if (early() && (m_[V_PITCH] >> 12) < 4)
        for (u32 n = 0, pos = u32(m_[V_PHASE]) << 4, step = u32(m_[V_PITCH]) << 4; n < kBlock; ++n, pos += step)
            m_[INDEX_SCRATCH + n] = static_cast<u16>((pos >> 8) & 0xFC);
    const bool iir = (m_[V_FILTER] & 0x20) && !(m_[V_IIR_COEFS + 3] == 0 && m_[V_IIR_COEFS + 2] == 0 &&
                                                m_[V_IIR_COEFS + 1] == 0 && m_[V_IIR_COEFS] == 0x7FFF);
    if (!job_ || m_[V_DIST_COEF] || (m_[V_FILTER] & 0x1F) || iir) return resample();
    const bool positional = m_[V_AUTO_MIXER] != 0;
    const int kept = positional ? 1 : std::clamp<int>(m_[V_DELAY_COUNT], 1, kBlock);
    u16 prefix = 0;
    if (!positional)
        for (int k = 0; k < 6; ++k)
            if (m_[V_SENDS + k * 4]) prefix = std::max<u16>(prefix, m_[V_SENDS + k * 4 + 3] & 0xFF);
    copy_words(V_RESAMPLE_HISTORY, RAW - 4, 4);
    const u16 phase = m_[V_PHASE], pitch = m_[V_PITCH];
    const s16* raw = reinterpret_cast<const s16*>(&m_[RAW - 4]);
    const s16 last = interpolate(reinterpret_cast<const s16*>(&m_[RESAMPLE_COEFS]), raw, phase, pitch, kBlock - kept,
                                 kBlock, reinterpret_cast<s16*>(&m_[VOICE_OUT]));
    Synthesis& s = *job_;
    if (!s.coefs_taken) {
        std::copy(&m_[RESAMPLE_COEFS], &m_[RESAMPLE_COEFS + 0x100], s.coefs);
        s.coefs_taken = true;
    }
    const u32 step = u32(pitch) << 4, end = u32(u16(phase << 4)) + step * (kBlock - 1);
    const u32 words = (end >> 16) + ((pitch >> 12) >= 4 ? 1 : 4);
    const u32 at = static_cast<u32>(s.samples.size());
    s.samples.resize(at + words + prefix + kBlock);
    std::copy(raw, raw + words, &s.samples[at]);
    voice_out_ = at + words + prefix;
    voice_prefix_ = prefix;
    prefix_taken_ = false;
    s.resamples.push_back({at, voice_out_, phase, pitch});
    pending_phase_ = phase;
    pending_pitch_ = pitch;
    end_resample(phase, pitch, last);
}

// Whether the voice in the voice block writes all 80 output words before reading them:
// all but the sources that generate nothing.
bool JaudioDsp::writes_voice_out() const {
    if (m_[V_PAUSED]) return true;
    u16 type = m_[V_TYPE];
    if (type == SOURCE_AFC_HQ || type == SOURCE_AFC_LQ || type == SOURCE_PCM8_ARAM || type == SOURCE_PCM16_ARAM ||
        type == SOURCE_PCM16_MRAM_DIRECT || type == SOURCE_PCM16_MRAM_RESAMPLED)
        return true;
    switch (type & 0x3F) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07: case 0x0A: case 0x0B: case 0x0C:
        return true;
    default:
        return false;
    }
}

// The output words of the last voice that resampled on the DSP thread, from its raw
// buffer and table, which no voice has written since.
void JaudioDsp::materialize() {
    if (!pending_) return;
    pending_ = false;
    interpolate(reinterpret_cast<const s16*>(&m_[RESAMPLE_COEFS]), reinterpret_cast<const s16*>(&m_[RAW - 4]),
                pending_phase_, pending_pitch_, 0, kBlock, reinterpret_cast<s16*>(&m_[VOICE_OUT]));
}

// ---- Voice filters ---------------------------------------------------------------------------
void JaudioDsp::filter_voice() {
    if (s16 k = galaxy() ? 0 : rs(V_DIST_COEF)) {
        // y[n] = y[n-1] + k * (x[n] - x[n-1]) / 128
        if (m_[V_RESET]) m_[V_DIST_Y] = m_[V_DIST_X] = 0;
        s16 x_prev = rs(V_DIST_X), y = rs(V_DIST_Y);
        for (int n = 0; n < kBlock; ++n) {
            s16 x = rs(VOICE_OUT + n);
            s16 d = static_cast<s16>(x - x_prev);
            y = mid_sat(((2 * s64(d) * k) << 8) + (s64(y) << 16));
            ws(VOICE_OUT + n, y);
            x_prev = x;
        }
        ws(V_DIST_Y, y);
        ws(V_DIST_X, x_prev);
    }
    filtered_ = VOICE_OUT;
    if (int taps = m_[V_FILTER] & 0x1F) {
        filtered_ = static_cast<u16>(VOICE_OUT - taps);
        copy_words(V_FIR_HISTORY, filtered_, taps);
        fir(V_FIR_COEFS, filtered_, taps, !job_);
        copy_words(filtered_ + kBlock, V_FIR_HISTORY, taps);
    }
    if ((m_[V_FILTER] & 0x20) && !(m_[V_IIR_COEFS + 3] == 0 && m_[V_IIR_COEFS + 2] == 0 &&
                                   m_[V_IIR_COEFS + 1] == 0 && m_[V_IIR_COEFS] == 0x7FFF)) {
        // y[n] = 2 * (c0 x[n-1] + c1 x[n-2] + c2 y[n-1] + c3 y[n-2]) / 65536, saturated.
        s16 c[4];
        for (int i = 0; i < 4; ++i) c[i] = rs(V_IIR_COEFS + i);
        s16 x1 = rs(V_IIR_HISTORY), x2 = rs(V_IIR_HISTORY + 1);
        s16 y1 = rs(V_IIR_HISTORY + 2), y2 = rs(V_IIR_HISTORY + 3);
        for (int n = 0; n < kBlock; ++n) {
            s16 x = rs(filtered_ + n);
            s16 y = mid_sat(2 * (s64(c[0]) * x1 + s64(c[1]) * x2 + s64(c[2]) * y1 + s64(c[3]) * y2));
            ws(filtered_ + n, y);
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
        }
        ws(V_IIR_HISTORY, x1);
        ws(V_IIR_HISTORY + 1, x2);
        ws(V_IIR_HISTORY + 2, y1);
        ws(V_IIR_HISTORY + 3, y2);
    }
}

// ---- Voice mixers ------------------------------------------------------------------------------
// Six routed sends {bus, target, current, delay word}. The current gain reaches the
// target over the block's first 65 samples; the delay word's low byte (samples taken from the
// previous block's tail) steps once per block toward its high byte. A stop request
// halves the targets and ends the voice once every current gain is zero.
void JaudioDsp::mix_sends() {
    u16 kept = m_[V_DELAY_COUNT];
    for (int j = 0; j < kept; ++j) m_[(filtered_ - 1 - j) & 0xFFF] = m_[(V_DELAY_HISTORY_END - j) & 0xFFF];
    if (m_[V_STOP]) {
        bool any = false;
        for (int k = 0; k < 6; ++k) {
            u16 current = m_[V_SENDS + k * 4 + 2];
            m_[V_SENDS + k * 4 + 1] = current >> 1;
            any |= current != 0;
        }
        if (!any) m_[V_DONE] = 1;
    }
    for (int k = 0; k < 6; ++k) {
        u16 send = static_cast<u16>(V_SENDS + k * 4);
        u16 bus = m_[send];
        s16 target = rs(send + 1), current = rs(send + 2);
        s32 delta = static_cast<s32>((s64(target - current) << 16) >> 5);
        u16 word = m_[send + 3];
        u16 delay = word & 0xFF;
        u16 wanted = (word & 0x8000) ? (0xFF00 | (word >> 8)) : (word >> 8);
        if (wanted != delay) ws(send + 3, mid_sat((s64(s16(word)) + (wanted > delay ? 1 : -1)) << 16));
        if (bus) current = mix(static_cast<u16>(filtered_ - delay), bus, current, delta);
        ws(send + 2, current);
    }
    for (int j = 0; j < kept; ++j) m_[(V_DELAY_HISTORY_END - j) & 0xFFF] = m_[(filtered_ + 79 - j) & 0xFFF];
}

// Automatic mixer (Sunshine): pan (high byte) and front/rear position (low byte) index a
// quarter sine table into four dry and four effect gains; its volume jumps to the
// target each block while the eight gains ramp across it.
void JaudioDsp::mix_positional() {
    if (m_[V_STOP]) {
        u16 current = m_[V_AM_CURRENT];
        m_[V_AM_TARGET] = current >> 1;
        if (current == 0) m_[V_DONE] = 1;
    }
    u16 word = m_[V_PAN];
    u16 pan = (word & 0x8000) ? (0xFF00 | (word >> 8)) : (word >> 8);
    u16 rear = word & 0x7F;
    auto sine = [&](u16 i) { return rs(SINE_TABLE + i); };
    s64 left = sine(pan ^ 0x7F), right = sine(pan), front = sine(rear ^ 0x7F), back = sine(rear);
    // The later microcode saturates the pan into a table index past the sine table.
    if (later() && (word & 0x8000)) left = right = 0;
    const s64 k = variant_ == Variant::Pikmin2 || galaxy_mix() ? 2 : 1;
    s16 g[4] = {mid_sat(k * left * front), mid_sat(k * right * front), mid_sat(k * back * left),
                mid_sat(k * right * back)};
    for (int i = 0; i < 4; ++i) ws(SCRATCH_B00 + i, g[i]);
    s16 current = rs(V_AM_CURRENT), fx = rs(V_FX);
    s16 fx_current = mid_sat(2 * s64(fx) * current);
    s16 target = rs(V_AM_TARGET);
    ws(V_AM_CURRENT, target);
    s16 delta = mid_sat((s64(target) - current) << 16);
    s16 gain[8], step[8];
    for (int i = 0; i < 4; ++i) {
        gain[i] = mid_sat(k * g[i] * current);
        gain[4 + i] = mid_sat(k * (k == 2 ? g[i] : gain[i]) * fx_current);
        step[i] = mid_sat(k * u16(g[i]) * delta);
        step[4 + i] = mid_sat(k * step[i] * fx);
    }
    for (int i = 0; i < 8; ++i) {
        ws(SCRATCH_B00 + 4 + i, gain[i]);
        ws(SCRATCH_B00 + 12 + i, step[i]);
    }
    const u32 samples = job_ ? capture(filtered_) : 0;
    const u16* destinations = galaxy_mix() ? kGalaxyPositionalDestinations : kPositionalDestinations;
    for (int i = 0; i < 8; ++i) {
        const s32 delta = static_cast<s32>((s64(step[i]) << 16) >> 5);
        if (job_) record(samples, destinations[i], gain[i], delta);
        else mix_ramp(filtered_, destinations[i], gain[i], delta);
    }
}

} // namespace starlet::dsp
