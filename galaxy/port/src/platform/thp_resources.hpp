#pragma once
#include "assets/byte_view.hpp"
#include <array>
#include <revolution/thp.h>
namespace galaxy::platform {
constexpr unsigned thp_audio_sample_limit = 8192;
THPHeader read_thp_header(assets::ByteView, std::uint64_t file_bytes);
THPFrameCompInfo read_thp_components(assets::ByteView);
THPVideoInfo read_thp_video_info(assets::ByteView);
THPAudioInfo read_thp_audio_info(assets::ByteView);
std::array<std::uint32_t, 16> read_thp_frame_sizes(assets::ByteView, const THPFrameCompInfo &, unsigned audio_tracks);
unsigned decode_thp_audio(assets::ByteView, std::int16_t *output, std::size_t output_samples, unsigned max_samples,
                          bool planar = false);
} // namespace galaxy::platform
