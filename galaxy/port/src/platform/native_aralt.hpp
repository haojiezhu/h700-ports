#pragma once

#include <cstdint>

namespace galaxy::platform {
// Lifecycle owner calls this only after ARAM users have stopped.
void reset_aram_service() noexcept;
// Stream handles are ARAM offsets, never truncated host pointers.
std::uint32_t checked_audio_aram_offset(const void*, std::uint32_t bytes);
// Borrowed until shutdown; the caller synchronizes reads against DMA writes.
const std::uint8_t* audio_aram_span(std::uint32_t offset, std::uint32_t bytes);
}
