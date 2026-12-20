#pragma once
#include "assets/byte_view.hpp"
#include <array>
namespace galaxy::assets {
struct AstHeader {
    std::uint8_t format, volume;
    std::uint16_t channels;
    bool loop;
    std::uint32_t rate, samples, loop_start, loop_end, block_bytes;
};
struct AstRead {std::uint32_t offset, size;};
struct AstBlock {
    std::uint32_t channel_bytes, zero_tail_bytes;
    std::array<std::array<std::int16_t,2>,6> history{};
};
// Original samples stay big-endian. These functions decode metadata only.
AstHeader decode_ast_header(ByteView, std::uint32_t file_bytes);
void validate_ast_buffers(const AstHeader&, std::uint32_t block_bytes,
                          std::uint32_t max_channels, std::uint32_t aram_bytes);
AstRead plan_ast_read(std::uint32_t file_bytes, std::uint32_t block_bytes,
                     std::uint32_t channels, std::uint32_t index,
                     std::uint32_t last, std::size_t capacity);
// Final blocks may omit up to 32 bytes per channel; zero_tail_bytes reports
// the initialized tail storage required before copying declared channel spans.
AstBlock decode_ast_block(ByteView, std::uint32_t channels, std::uint32_t block_bytes, bool final = false);
} // namespace galaxy::assets
