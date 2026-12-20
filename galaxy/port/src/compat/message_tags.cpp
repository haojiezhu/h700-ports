#include "compat/message_tags.hpp"
#include <stdexcept>

namespace galaxy::text {
namespace {
void check(const PetariChar16* header, std::size_t byte, std::size_t count) {
    const auto available = tag_bytes(header) - 2;
    if (byte > available || count > available - byte)
        throw std::runtime_error("message tag payload outside declared length");
}
} // namespace

std::size_t tag_bytes(const PetariChar16* header) {
    if (!header)
        throw std::runtime_error("null message tag");
    const auto bytes = static_cast<unsigned>(header[0]) >> 8;
    if (bytes < 6 || (bytes & 1))
        throw std::runtime_error("invalid message tag length");
    return bytes;
}
std::uint8_t tag_byte(const PetariChar16* header, std::size_t byte) {
    check(header, byte, 1);
    return static_cast<std::uint8_t>(header[byte / 2] >> ((byte & 1) ? 0 : 8));
}
std::uint16_t tag_u16(const PetariChar16* header, std::size_t byte) {
    check(header, byte, 2);
    return static_cast<std::uint16_t>((tag_byte(header, byte) << 8) | tag_byte(header, byte + 1));
}
std::uint32_t tag_u32(const PetariChar16* header, std::size_t byte) {
    check(header, byte, 4);
    return (std::uint32_t(tag_u16(header, byte)) << 16) | tag_u16(header, byte + 2);
}
void set_tag_u32(PetariChar16* header, std::size_t byte, std::uint32_t value) {
    check(header, byte, 4);
    if (byte & 1)
        throw std::runtime_error("unaligned native message tag write");
    header[byte / 2] = static_cast<PetariChar16>(value >> 16);
    header[byte / 2 + 1] = static_cast<PetariChar16>(value);
}
void copy_tag_text(PetariChar16* destination, std::size_t capacity, const PetariChar16* header, std::size_t byte,
                   std::size_t units) {
    if (!destination || units >= capacity || units > SIZE_MAX / 2)
        throw std::runtime_error("message tag text exceeds destination");
    check(header, byte, units * 2);
    for (std::size_t i = 0; i < units; ++i)
        destination[i] = tag_u16(header, byte + i * 2);
    destination[units] = 0;
}
std::size_t validate_message(const PetariChar16* text, std::size_t available_units) {
    if (!text)
        throw std::runtime_error("null message text");
    for (std::size_t i = 0; i < available_units;) {
        if (!text[i])
            return i;
        if (text[i] != 0x1a) {
            ++i;
            continue;
        }
        if (available_units - i < 3)
            throw std::runtime_error("truncated message tag header");
        const auto units = tag_bytes(text + i + 1) / 2;
        if (units > available_units - i)
            throw std::runtime_error("truncated message tag payload");
        const auto* header = text + i + 1;
        const auto group = tag_byte(header, 1);
        const auto id = tag_u16(header, 2);
        if ((group == 1 && id == 0) || (group == 5 && id == 0) || (group == 255 && id == 0))
            (void)tag_u16(header, 4);
        if (group == 255 && id == 0 && tag_byte(header, 4) >= 12)
            throw std::runtime_error("invalid message color index");
        if (group == 8 && id == 0)
            (void)tag_u32(header, 4);
        if ((group == 6 || group == 7) && units != 7)
            throw std::runtime_error("unsupported argument tag shape");
        if (group == 255 && id == 2) {
            const auto base = tag_byte(header, 4);
            const auto ruby = (tag_bytes(header) - 8) / 2;
            if (tag_bytes(header) < 10 || base == 0 || base >= 32 || ruby == 0 || ruby >= 32)
                throw std::runtime_error("unsupported ruby tag shape");
            if (base >= available_units - i - units)
                throw std::runtime_error("truncated ruby base text");
            for (std::size_t j = 0; j < base; ++j)
                if (text[i + units + j] == 0 || text[i + units + j] == 0x1a)
                    throw std::runtime_error("invalid ruby base text");
        }
        i += units;
    }
    throw std::runtime_error("unterminated message text");
}
void ArgumentBindings::clear() noexcept {
    strings_.clear();
    message_ = nullptr;
    units_ = 0;
}
void ArgumentBindings::bind(const PetariChar16* message, std::size_t units, const PetariChar16* tag,
                            const PetariChar16* value) {
    if (message_ != message || units_ != units)
        clear();
    message_ = message;
    units_ = units;
    const auto start = reinterpret_cast<std::uintptr_t>(message);
    const auto at = reinterpret_cast<std::uintptr_t>(tag);
    if (!message || at < start || (at - start) % sizeof(PetariChar16) || (at - start) / sizeof(PetariChar16) >= units)
        throw std::runtime_error("argument binding outside message");
    strings_[(at - start) / sizeof(PetariChar16)] = value;
}
const PetariChar16* ArgumentBindings::find(const PetariChar16* tag) const noexcept {
    const auto start = reinterpret_cast<std::uintptr_t>(message_);
    const auto at = reinterpret_cast<std::uintptr_t>(tag);
    if (!message_ || at < start || (at - start) % sizeof(PetariChar16) || (at - start) / sizeof(PetariChar16) >= units_)
        return nullptr;
    const auto found = strings_.find((at - start) / sizeof(PetariChar16));
    return found == strings_.end() ? nullptr : found->second;
}
} // namespace galaxy::text
