#pragma once
#include "assets/byte_view.hpp"
#include <string>
#include <vector>
namespace galaxy::assets {
struct WaveMetadata {
    std::uint16_t id;
    std::uint8_t format, base_key;
    float rate;
    std::int32_t start, length, loop_start, loop_end, samples;
    std::int16_t last, penultimate;
    bool loop;
};
struct WaveArchiveMetadata {
    std::string filename;
    std::vector<WaveMetadata> waves;
};
struct WsysMetadata {
    std::vector<WaveArchiveMetadata> groups;
    std::uint32_t table_size = 1;
};
WsysMetadata read_wsys(ByteView);
} // namespace galaxy::assets
