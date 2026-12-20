#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace starlet::dsp {

// A record of what the CPU hands the audio DSP and what a DSP model returned, for replay through
// another model or Dolphin's DSP LLE interpreter (tools/dsp_replay, docs/DSP-replay.md).
//
// The file is "SDSPREC1" then events: a type byte and little-endian fields.
//   MailIn    u32 mail             the CPU wrote the DSP's mailbox
//   Control   u16 value            the CPU wrote the DSP control register
//   MailOut   u32 mail, u8 irq     the model posted a mail, with the DSP interrupt or not
//   Interrupt                      the model raised the DSP interrupt without a mail
//   Main      u32 address, u32 n, n bytes
//             main memory as the model read it, where it differs from what the record held
//   Check     u32 address, u32 n   main memory the model touched since the previous CPU event
//   Result    u32 address, u32 n, n bytes
//             bytes inside the checked ranges the model changed, with their new value
//   Aram      u32 address, u32 n, n bytes   ARAM written by the CPU's ARAM DMA
//   Microcode u32 hash, u32 address, u32 length, u16 entry
//
// A step is the model's work between two CPU events (MailIn, Control, Aram). Main precedes the
// first CPU event of its step; Check and Result close the step, before the next CPU event.
enum class Event : std::uint8_t {
    MailIn = 1, Control, MailOut, Interrupt, Main, Check, Result, Aram, Microcode,
};

class Recorder {
public:
    // Main memory size: physical addresses (masked with 0x3FFFFFFF) at or above it are not recorded.
    explicit Recorder(std::uint32_t main_size = 0x01800000);
    ~Recorder();
    bool open(const char* path);
    bool active() const { return file_ != nullptr; }
    void close();

    void mail_in(std::uint32_t mail);
    void control(std::uint16_t value);
    void mail_out(std::uint32_t mail, bool interrupt);
    void interrupt();
    // The model is about to read or write [address, address + size) through `data`, which must
    // stay valid until the next CPU event.
    void main_access(std::uint32_t address, const std::uint8_t* data, std::uint32_t size);
    void aram_write(std::uint32_t address, const std::uint8_t* data, std::uint32_t size);
    void microcode(std::uint32_t hash, std::uint32_t address, std::uint32_t length, std::uint16_t entry);

private:
    struct Touch {
        std::uint32_t address, size;
        const std::uint8_t* data;
        std::vector<std::uint8_t> before;
    };
    void cpu_event();
    void put(const void* p, std::size_t n);
    void u8(std::uint8_t v) { put(&v, 1); }
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void block(Event, std::uint32_t address, const std::uint8_t* data, std::uint32_t size);

    std::FILE* file_ = nullptr;
    std::uint32_t mask_;
    struct Free {
        void operator()(std::uint8_t* p) const;
    };
    // Main memory as a replay holds it: every byte a Main or Result event set. Zeroed by calloc,
    // so a large main size costs only the pages the model touches.
    std::unique_ptr<std::uint8_t[], Free> image_, known_;
    std::vector<Touch> touched_;
};

} // namespace starlet::dsp
