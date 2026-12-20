// Dolphin's DSP LLE interpreter as the audio DSP, running the game's own microcode
// (GCRT_DSP_LLE=ROM_DIR, builds with GC_DSP_LLE). The CPU thread steps it to the guest
// time of each DSP register access and every 250 us.
//
// GCRT_DSP_COMPARE=FILE also runs the host model on the same CPU input. The model's
// mails, interrupts and DMA to main memory go to the comparison, never to the game; the
// file gets one line per render command and a summary.
//
// GCRT_DSP_PROBE=PC,... (hex) with the comparison steps the LLE to each of these PCs in
// turn as the model reaches its matching checkpoint, compares data memory and copies the
// LLE's into the model, so a difference shows where it starts. GCRT_DSP_PROBE_VOICE names
// the per-voice PC, GCRT_DSP_PROBE_LINES caps the report (500).
//
// Diagnostics: GCRT_DSP_LLE_WATCH=PC,... logs PC arrivals, GCRT_DSP_LLE_TRACE=1 logs mails
// and interrupts (2 adds DMA), GCRT_DSP_LLE_DUMP=DIR saves each uploaded microcode.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace gcrt {

class DspLle {
public:
    virtual ~DspLle() = default;
    // Runs the DSP up to the current guest time.
    virtual void advance() = 0;
    virtual void write_mail_high(std::uint16_t) = 0;
    virtual void write_mail_low(std::uint16_t) = 0;
    // CPU-to-DSP mailbox, with the valid bit.
    virtual std::uint32_t cpu_mailbox() = 0;
    // DSP-to-CPU mailbox; reading the low half takes the mail.
    virtual std::uint16_t read_mail_high() = 0;
    virtual std::uint16_t read_mail_low() = 0;
    // The DSP's control bits (reset, external interrupt, halt, init).
    virtual std::uint16_t write_control(std::uint16_t) = 0;
    virtual std::uint16_t read_control() = 0;

    // The model's outputs for the comparison.
    virtual bool comparing() const = 0;
    virtual void model_mail(std::uint32_t mail, bool interrupt) = 0;
    virtual void model_interrupt() = 0;
    virtual void model_dma(std::uint32_t address, const std::uint16_t* words, std::uint32_t count) = 0;
    virtual void model_checkpoint(std::uint16_t* dram) = 0;
    virtual void finish() = 0;
};

// Bits of the CPU's DSP control register that belong to the DSP.
constexpr std::uint16_t kDspLleControlMask = 0x0C07;

// nullptr when the ROM is missing. interrupt runs when the DSP raises its interrupt.
std::unique_ptr<DspLle> create_dsp_lle(const char* rom_dir, const char* compare_path, std::function<void()> interrupt);

} // namespace gcrt
