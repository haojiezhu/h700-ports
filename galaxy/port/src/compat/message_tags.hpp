#pragma once

#include "compat/native_text.h"
#include <cstddef>
#include <cstdint>
#include <map>

namespace galaxy::text {

// Tags remain native 16-bit words; their byte fields use original big-endian order.
std::size_t tag_bytes(const PetariChar16* header);
std::uint8_t tag_byte(const PetariChar16* header, std::size_t byte);
std::uint16_t tag_u16(const PetariChar16* header, std::size_t byte);
std::uint32_t tag_u32(const PetariChar16* header, std::size_t byte);
void set_tag_u32(PetariChar16* header, std::size_t byte, std::uint32_t value);
void copy_tag_text(PetariChar16* destination, std::size_t capacity, const PetariChar16* header, std::size_t byte,
                   std::size_t units);
std::size_t validate_message(const PetariChar16* text, std::size_t available_units);

class ArgumentBindings {
public:
    void clear() noexcept;
    void bind(const PetariChar16* message, std::size_t units, const PetariChar16* tag, const PetariChar16* value);
    const PetariChar16* find(const PetariChar16* tag) const noexcept;

private:
    const PetariChar16* message_ = nullptr;
    std::size_t units_ = 0;
    std::map<std::size_t, const PetariChar16*> strings_;
};

} // namespace galaxy::text
