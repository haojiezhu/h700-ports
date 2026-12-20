#include "assets/wsys.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace galaxy::assets {
namespace {
std::size_t offset(ByteView bytes, std::size_t at, std::size_t size) {
    auto value = bytes.be32(at);
    if (!value)
        throw AssetError("null WSYS metadata offset");
    bytes.check(value, size);
    return value;
}
void tag(ByteView bytes, std::size_t at, std::uint32_t expected) {
    if (bytes.be32(at) != expected)
        throw AssetError("invalid WSYS metadata tag");
}
std::int32_t signed_word(std::uint32_t bits) {
    return bits <= INT32_MAX ? static_cast<std::int32_t>(bits)
                             : static_cast<std::int32_t>(std::int64_t(bits) - 0x100000000ll);
}
std::int16_t signed_half(std::uint16_t bits) {
    return bits <= INT16_MAX ? static_cast<std::int16_t>(bits) : static_cast<std::int16_t>(int(bits) - 65536);
}
} // namespace
WsysMetadata read_wsys(ByteView bytes) {
    if (bytes.size() > 32 * 1024 * 1024)
        throw AssetError("WSYS source exceeds native resource budget");
    bytes.check(0, 24);
    tag(bytes, 0, 0x57535953);
    const auto size = bytes.be32(4);
    if (size < 24)
        throw AssetError("short WSYS resource");
    bytes = bytes.subview(0, size);
    const auto winf = offset(bytes, 16, 8), wbct = offset(bytes, 20, 12);
    tag(bytes, winf, 0x57494e46);
    tag(bytes, wbct, 0x57424354);
    const auto count = bytes.be32(wbct + 8), archives = bytes.be32(winf + 4);
    if (count > 32 || archives < count)
        throw AssetError("WSYS groups exceed the primary 32-bit load mask");
    bytes.check(winf + 8, std::size_t(count) * 4);
    bytes.check(wbct + 12, std::size_t(count) * 4);
    WsysMetadata result;
    result.groups.reserve(count);
    std::size_t total = 0;
    for (std::uint32_t group = 0; group < count; ++group) {
        const auto archive = offset(bytes, winf + 8 + group * 4, 0x74),
                   scene = offset(bytes, wbct + 12 + group * 4, 16);
        tag(bytes, scene, 0x53434e45);
        const auto ctrl = offset(bytes, scene + 12, 8);
        tag(bytes, ctrl, 0x432d4446);
        const auto waves = bytes.be32(ctrl + 4), available = bytes.be32(archive + 0x70);
        if (waves > available || waves > 65535 - total)
            throw AssetError("WSYS wave metadata exceeds table/storage budget");
        total += waves;
        bytes.check(ctrl + 8, std::size_t(waves) * 4);
        bytes.check(archive + 0x74, std::size_t(waves) * 4);
        WaveArchiveMetadata output;
        output.filename = std::string(bytes.cstring(archive, 0x70));
        output.waves.reserve(waves);
        for (std::uint32_t i = 0; i < waves; ++i) {
            const auto wave = offset(bytes, archive + 0x74 + i * 4, 0x24),
                       id_record = offset(bytes, ctrl + 8 + i * 4, 4);
            const auto id = static_cast<std::uint16_t>(bytes.be32(id_record) & 65535);
            if (id == 65535)
                throw AssetError("WSYS wave ID exceeds primary bank table count");
            const auto rate = bytes.be_float(wave + 4);
            if (!std::isfinite(rate) || rate < 0)
                throw AssetError("invalid WSYS wave rate");
            output.waves.push_back({id, bytes.u8(wave + 1), bytes.u8(wave + 2), rate,
                                    signed_word(bytes.be32(wave + 8)), signed_word(bytes.be32(wave + 12)),
                                    signed_word(bytes.be32(wave + 20)), signed_word(bytes.be32(wave + 24)),
                                    signed_word(bytes.be32(wave + 28)), signed_half(bytes.be16(wave + 32)),
                                    signed_half(bytes.be16(wave + 34)), bytes.be32(wave + 16) != 0});
            result.table_size = std::max(result.table_size, std::uint32_t(id) + 1);
        }
        result.groups.push_back(std::move(output));
    }
    return result;
}
} // namespace galaxy::assets
