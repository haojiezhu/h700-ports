#pragma once

#include "assets/byte_view.hpp"

namespace galaxy::assets {

bool is_yaz0(const Bytes& source);
bool is_yaz0(ByteView source);
std::size_t yaz0_decoded_size(ByteView source);
// Failure may leave a prefix written; caller retains ownership of destination.
std::size_t decompress_yaz0_into(ByteView source, void* destination, std::size_t capacity);
Bytes decompress_yaz0(const Bytes& source, std::size_t max_output_size);
Bytes decompress_yaz0(ByteView source, std::size_t max_output_size);

} // namespace galaxy::assets
