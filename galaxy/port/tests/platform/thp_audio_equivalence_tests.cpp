// Starlet's THP ADPCM decoder against Petari's THPAudioDecode, which Galaxy used before, on random
// records of every length: the samples must be identical.
#define STARLET_SDK_TYPES_ONLY
#include "starlet/thp/thp.hpp"
#undef STARLET_SDK_TYPES_ONLY
#include <revolution/thp.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {
std::int16_t be16(const std::uint8_t* p) {
    const auto word = std::uint16_t(p[0] << 8 | p[1]);
    std::int16_t value;
    std::memcpy(&value, &word, 2);
    return value;
}
// Galaxy's former path: the record's big-endian header rebuilt natively for the SDK decoder.
unsigned petari(const std::vector<std::uint8_t>& record, unsigned right, unsigned samples, std::int16_t* out, bool planar) {
    const std::size_t encoded = (std::size_t(samples) + 13) / 14 * 8;
    struct Packet {
        THPAudioRecordHeader header{};
        std::array<u8, 2 * ((starlet::thp::audio_sample_limit + 13) / 14) * 8> data;
    } packet;
    packet.header.offsetNextChannel = right ? u32(encoded) : 0;
    packet.header.sampleSize = samples;
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned j = 0; j < 2; ++j) {
            packet.header.lCoef[i][j] = be16(&record[8 + (i * 2 + j) * 2]);
            packet.header.rCoef[i][j] = be16(&record[40 + (i * 2 + j) * 2]);
        }
    packet.header.lYn1 = be16(&record[72]);
    packet.header.lYn2 = be16(&record[74]);
    packet.header.rYn1 = be16(&record[76]);
    packet.header.rYn2 = be16(&record[78]);
    std::memcpy(packet.data.data(), &record[80], encoded);
    if (right) std::memcpy(packet.data.data() + encoded, &record[80 + right], encoded);
    return THPAudioDecode(out, reinterpret_cast<u8*>(&packet), planar ? 1 : 0);
}
} // namespace

int main() {
    std::mt19937 random(7);
    unsigned records = 0;
    for (unsigned round = 0; round < 3000; ++round) {
        const unsigned samples = 1 + random() % (round < 200 ? 40 : starlet::thp::audio_sample_limit);
        const std::size_t encoded = (std::size_t(samples) + 13) / 14 * 8;
        const bool stereo = random() & 1;
        const unsigned right = stereo ? unsigned(encoded + (random() % 3) * 8) : 0;
        std::vector<std::uint8_t> record(80 + (stereo ? right + encoded : encoded));
        for (auto& byte : record) byte = std::uint8_t(random());
        auto put32 = [&](unsigned at, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) record[at + i] = std::uint8_t(v >> (24 - 8 * i)); };
        put32(0, right);
        put32(4, samples);
        for (const bool planar : {false, true}) {
            std::vector<std::int16_t> expected(samples * 2, 0x1111), actual(samples * 2, 0x1111);
            const auto old_count = petari(record, right, samples, expected.data(), planar);
            const auto new_count = starlet::thp::decode_audio(record.data(), record.size(), actual.data(), actual.size(),
                                                              starlet::thp::audio_sample_limit, planar);
            if (old_count != new_count || expected != actual) {
                std::fprintf(stderr, "THP audio differs: samples=%u stereo=%d planar=%d\n", samples, int(stereo), int(planar));
                return 1;
            }
            ++records;
        }
    }
    std::printf("THP audio: %u records identical to Petari's THPAudioDecode\n", records);
}
