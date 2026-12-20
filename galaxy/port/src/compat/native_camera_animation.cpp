#include "compat/native_camera_animation.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <cmath>
#include <cstring>

namespace galaxy::compat {
namespace {
struct Layout {
    bool key;
    std::size_t info_bytes, value_word, values;
    std::uint32_t frames;
};
Layout inspect(assets::ByteView source) {
    source.check(0, 32);
    if (source.size() > native_archive_byte_limit || source.be32(0) != 0x414e444f || !source.be32(8) ||
        !source.be32(24))
        throw assets::AssetError("invalid canonical camera-animation header");
    const auto type = source.be32(4);
    if (type != 0x43414e4d && type != 0x434b414e)
        throw assets::AssetError("unsupported camera-animation type");
    Layout layout{type == 0x434b414e, type == 0x434b414e ? 96u : 64u, 0, 0, source.be32(24)};
    const auto offset = source.be32(28);
    if (offset < layout.info_bytes)
        throw assets::AssetError("camera values overlap component records");
    source.check(32, offset);
    layout.value_word = 32 + std::size_t(offset);
    const auto bytes = source.be32(layout.value_word);
    if (!bytes || bytes % 4)
        throw assets::AssetError("invalid camera float-table size");
    source.check(layout.value_word + 4, bytes);
    layout.values = bytes / 4;
    const auto record = layout.key ? 12u : 8u;
    for (unsigned component = 0; component < 8; ++component) {
        const auto at = 32 + component * record;
        const auto count = source.be32(at), first = source.be32(at + 4);
        const auto stride = layout.key && count > 1 ? (source.be32(at + 8) == 0 ? 3u : 4u) : 1u;
        if (!count || first > layout.values || std::uint64_t(count) * stride > layout.values - first)
            throw assets::AssetError("camera component exceeds float table");
        if (layout.key && count > 1) {
            float previous = source.be_float(layout.value_word + 4 + std::size_t(first) * 4);
            for (unsigned key = 1; key < count; ++key) {
                const auto current =
                    source.be_float(layout.value_word + 4 + (std::size_t(first) + std::size_t(key) * stride) * 4);
                if (!(current > previous))
                    throw assets::AssetError("camera key times are not strictly increasing");
                previous = current;
            }
        }
    }
    for (std::size_t i = 0; i < layout.values; ++i)
        if (!std::isfinite(source.be_float(layout.value_word + 4 + i * 4)))
            throw assets::AssetError("non-finite camera-animation value");
    return layout;
}
constexpr char native_magic[4] = {'A', 'N', 'D', 'N'};
} // namespace
std::uint32_t native_camera_animation_frames(assets::ByteView source) {
    HostAllocationScope host;
    source.check(0, 32);
    if (!std::memcmp(source.data(), native_magic, 4)) {
        std::uint32_t frames;
        std::memcpy(&frames, source.data() + 24, 4);
        return frames;
    }
    return inspect(source).frames;
}
std::uint8_t *native_camera_animation(std::uint8_t *file, std::size_t size) {
    HostAllocationScope host;
    const assets::ByteView source(file, size);
    source.check(0, 4);
    if (!std::memcmp(file, native_magic, 4))
        return file;
    const auto layout = inspect(source);
    const auto convert = [&](std::size_t at) {
        const auto value = source.be32(at);
        std::memcpy(file + at, &value, 4);
    };
    for (unsigned at = 8; at < 32; at += 4)
        convert(at);
    for (std::size_t at = 32; at < 32 + layout.info_bytes; at += 4)
        convert(at);
    convert(layout.value_word);
    for (std::size_t i = 0; i < layout.values; ++i)
        convert(layout.value_word + 4 + i * 4);
    std::memcpy(file, native_magic, 4);
    return file;
}
} // namespace galaxy::compat
