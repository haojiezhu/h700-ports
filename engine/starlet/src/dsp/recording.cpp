#include "starlet/dsp/recording.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace starlet::dsp {

Recorder::Recorder(std::uint32_t main_size) : mask_(main_size) {}

Recorder::~Recorder() { close(); }

void Recorder::Free::operator()(std::uint8_t* p) const { std::free(p); }

bool Recorder::open(const char* path) {
    close();
    file_ = std::fopen(path, "wb");
    if (!file_) return false;
    image_.reset(static_cast<std::uint8_t*>(std::calloc(mask_, 1)));
    known_.reset(static_cast<std::uint8_t*>(std::calloc(mask_, 1)));
    if (!image_ || !known_) {
        std::fclose(file_);
        file_ = nullptr;
        return false;
    }
    touched_.clear();
    put("SDSPREC1", 8);
    return true;
}

void Recorder::close() {
    if (!file_) return;
    cpu_event();
    std::fclose(file_);
    file_ = nullptr;
}

void Recorder::put(const void* p, std::size_t n) { std::fwrite(p, 1, n, file_); }

void Recorder::u16(std::uint16_t v) {
    std::uint8_t b[2] = {std::uint8_t(v), std::uint8_t(v >> 8)};
    put(b, 2);
}

void Recorder::u32(std::uint32_t v) {
    std::uint8_t b[4] = {std::uint8_t(v), std::uint8_t(v >> 8), std::uint8_t(v >> 16), std::uint8_t(v >> 24)};
    put(b, 4);
}

void Recorder::block(Event e, std::uint32_t address, const std::uint8_t* data, std::uint32_t size) {
    u8(std::uint8_t(e));
    u32(address);
    u32(size);
    if (data) put(data, size);
}

void Recorder::mail_in(std::uint32_t mail) {
    if (!file_) return;
    cpu_event();
    u8(std::uint8_t(Event::MailIn));
    u32(mail);
}

void Recorder::control(std::uint16_t value) {
    if (!file_) return;
    cpu_event();
    u8(std::uint8_t(Event::Control));
    u16(value);
}

void Recorder::mail_out(std::uint32_t mail, bool interrupt) {
    if (!file_) return;
    u8(std::uint8_t(Event::MailOut));
    u32(mail);
    u8(interrupt ? 1 : 0);
}

void Recorder::interrupt() {
    if (!file_) return;
    u8(std::uint8_t(Event::Interrupt));
}

void Recorder::microcode(std::uint32_t hash, std::uint32_t address, std::uint32_t length, std::uint16_t entry) {
    if (!file_) return;
    u8(std::uint8_t(Event::Microcode));
    u32(hash);
    u32(address);
    u32(length);
    u16(entry);
}

// Bytes already touched in this step are the model's own: only the others are inputs.
void Recorder::main_access(std::uint32_t address, const std::uint8_t* data, std::uint32_t size) {
    if (!file_ || !data || !size) return;
    address &= 0x3FFFFFFF;
    if (address >= mask_) return;
    size = std::min(size, mask_ - address);
    for (const Touch& t : touched_)
        if (t.address == address && t.size == size && t.data == data) return;
    std::uint32_t i = 0;
    while (i < size) {
        auto fresh = [&](std::uint32_t k) {
            std::uint32_t a = address + k;
            return known_[a] != 2 && (!known_[a] || image_[a] != data[k]);
        };
        if (!fresh(i)) {
            if (known_[address + i] != 2) known_[address + i] = 2;
            ++i;
            continue;
        }
        std::uint32_t end = i;
        while (end < size && fresh(end)) ++end;
        block(Event::Main, address + i, data + i, end - i);
        std::memcpy(&image_[address + i], data + i, end - i);
        std::memset(&known_[address + i], 2, end - i);
        i = end;
    }
    touched_.push_back({address, size, data, {}});
}

// known_ is 1 for bytes the replay holds, 2 while they are touched in the current step.
void Recorder::cpu_event() {
    for (const Touch& t : touched_) {
        block(Event::Check, t.address, nullptr, t.size);
        std::uint32_t i = 0;
        while (i < t.size) {
            if (image_[t.address + i] == t.data[i]) {
                ++i;
                continue;
            }
            std::uint32_t end = i;
            while (end < t.size && image_[t.address + end] != t.data[end]) ++end;
            block(Event::Result, t.address + i, t.data + i, end - i);
            std::memcpy(&image_[t.address + i], t.data + i, end - i);
            i = end;
        }
    }
    for (const Touch& t : touched_) std::memset(&known_[t.address], 1, t.size);
    touched_.clear();
}

void Recorder::aram_write(std::uint32_t address, const std::uint8_t* data, std::uint32_t size) {
    if (!file_) return;
    cpu_event();
    block(Event::Aram, address, data, size);
}

} // namespace starlet::dsp
