#pragma once
#include "assets/byte_view.hpp"
namespace galaxy::compat {
// Frames of a canonical animation or of one native_camera_animation converted.
std::uint32_t native_camera_animation_frames(assets::ByteView);
// Converts a canonical camera animation to native byte order in place, as the game reads
// it in place: the first call validates it, swaps its words and marks its magic "ANDN";
// later calls find the mark. Nothing is allocated. Returns file.
std::uint8_t *native_camera_animation(std::uint8_t *file, std::size_t size);
} // namespace galaxy::compat
