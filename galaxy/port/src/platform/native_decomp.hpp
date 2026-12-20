#pragma once
#include "assets/byte_view.hpp"
namespace galaxy::platform {
// Decode from the beginning to retain the history required by a skipped prefix.
void decode_yaz0_slice(assets::ByteView, void* output, std::size_t capacity, std::uint32_t skip);
}
