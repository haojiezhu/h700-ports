#pragma once

#include "assets/bytes.hpp"
#include <algorithm>

namespace galaxy::assets::detail {

// read() supplies only physical input bytes and throws on exhaustion.
// The destination contains the entire requested output, including back-references.
template <class Read, class Checkpoint>
void decode_yaz0_payload(Read read, std::uint8_t* output, std::size_t output_size, Checkpoint checkpoint) {
    if (!output && output_size)
        throw AssetError("null Yaz0 destination");
    std::size_t written = 0, next_checkpoint = 0;
    while (written < output_size) {
        if (written >= next_checkpoint) {
            checkpoint();
            next_checkpoint = written + 65536;
        }
        const auto flags = read();
        for (unsigned bit = 0; bit < 8 && written < output_size; ++bit) {
            if ((flags & (0x80u >> bit)) != 0) {
                output[written++] = read();
                continue;
            }
            const auto first = read();
            const auto second = read();
            const std::size_t distance = ((first & 0x0fu) << 8) + second + 1;
            std::size_t count = (first >> 4) + 2;
            if ((first >> 4) == 0)
                count = read() + 18u;
            if (distance > written)
                throw AssetError("Yaz0 back-reference before output");
            // Pinned JKR/FileRipper stop the final run at the requested size.
            count = std::min(count, output_size - written);
            for (std::size_t i = 0; i < count; ++i) {
                output[written] = output[written - distance];
                ++written;
            }
        }
    }
}
} // namespace galaxy::assets::detail
