#include "assets/rfl.hpp"
#include <cmath>

namespace galaxy::assets {
namespace {
void require(bool value, const char* why) { if (!value) throw AssetError(why); }
template<class T> void store(std::uint8_t* bytes, std::size_t at, T value) { std::memcpy(bytes + at, &value, sizeof(value)); }
}
RflBundle::RflBundle(ByteView source) : source_(source) {
    source.check(0, 76);
    require(source.size() <= 16 * 1024 * 1024 && source.be16(0) == 18, "invalid RFL bundle header");
    version = source.be16(2);
    std::size_t previous_end = 76;
    for (unsigned i = 0; i < archives.size(); ++i) {
        const auto at = source.be32(4 + i * 4);
        require(at >= previous_end, "overlapping RFL archives");
        source.check(at, 4);
        auto& arc = archives[i];
        arc = {source.be16(at), source.be16(at + 2), at + 4};
        require(arc.count && arc.count <= 4096, "invalid RFL file count");
        const auto table_bytes = 4 * (std::size_t(arc.count) + 1);
        source.check(arc.offset, table_bytes);
        const auto origin = arc.offset + table_bytes;
        require(source.be32(arc.offset) == 0, "invalid first RFL file offset");
        std::uint32_t previous = 0;
        for (unsigned n = 1; n <= arc.count; ++n) {
            const auto next = source.be32(arc.offset + n * 4);
            require(next >= previous && next - previous <= arc.largest, "invalid RFL file range");
            source.check(origin + std::size_t(previous), next - previous);
            previous = next;
        }
        previous_end = origin + previous;
    }
}
ByteView RflBundle::file(unsigned archive, unsigned index) const {
    require(archive < archives.size(), "invalid RFL archive");
    const auto& arc = archives[archive];
    require(index < arc.count, "invalid RFL file index");
    const auto start = source_.be32(arc.offset + index * 4);
    const auto end = source_.be32(arc.offset + (index + 1) * 4);
    return source_.subview(arc.offset + 4 * (std::size_t(arc.count) + 1) + start, end - start);
}
void native_rfl_resource(ByteView source, unsigned archive, void* destination, std::size_t capacity) {
    require(destination && capacity >= source.size(), "small RFL destination");
    require(archive < 18, "invalid RFL archive");
    auto* output = static_cast<std::uint8_t*>(destination);
    std::memcpy(output, source.data(), source.size());
    constexpr std::uint32_t magic[18] = {0x62657264,0,0,0x66616365,0,0x66726864,0x676c6173,0,0x68616972,0x6d61736b,0,0,0,0x6e6f7365,0x6e736c6e,0,0x6361705f,0};
    if (magic[archive]) {
        require(source.be32(0) == magic[archive], "invalid RFL shape tag");
        std::size_t at = 4;
        if (archive == 3) {
            for (unsigned i = 0; i < 9; ++i, at += 4) {
                const auto value = source.be_float(at);
                require(std::isfinite(value), "nonfinite RFL shape transform");
                store(output, at, value);
            }
        }
        const auto positions = source.be16(at);
        store(output, at, positions); at += 2;
        if (!positions) return;
        std::array<unsigned, 3> counts{positions, 0, 0};
        const bool texcoords = archive != 0 && archive != 5 && archive != 8 && archive != 13;
        for (unsigned component = 0; component < (texcoords ? 3u : 2u); ++component) {
            if (component) { counts[component] = source.be16(at); store(output, at, std::uint16_t(counts[component])); at += 2; }
            const auto scalars = counts[component] * (component == 2 ? 2u : 3u);
            source.check(at, scalars * 2);
            for (unsigned i = 0; i < scalars; ++i, at += 2) store(output, at, source.be16(at));
        }
        const auto primitives = source.u8(at++);
        for (unsigned i = 0; i < primitives; ++i) {
            const auto vertices = source.u8(at++), primitive = source.u8(at++);
            require(primitive >= 0x80 && primitive <= 0xb8 && !(primitive & 7), "invalid RFL primitive");
            for (unsigned v = 0; v < vertices; ++v)
                for (unsigned c = 0; c < (texcoords ? 3u : 2u); ++c)
                    require(source.u8(at++) < counts[c], "RFL vertex index outside array");
        }
    } else {
        source.check(0, 32);
        const auto format = source.u8(0);
        const auto width = source.be16(2), height = source.be16(4);
        require(width && height && width <= 1024 && height <= 1024 && (format == 0 || format == 2 || format == 5), "unsupported RFL texture");
        require(!source.u8(8) && !source.u8(16), "unsupported indexed or mipmapped RFL texture");
        const auto tile_width = format == 5 ? 4u : 8u;
        const auto tile_height = format == 0 ? 8u : 4u;
        const auto bytes = ((width + tile_width - 1) / tile_width) * ((height + tile_height - 1) / tile_height) * 32;
        const auto image = source.be32(28);
        require(image >= 32, "RFL image overlaps header");
        source.check(image, bytes);
        for (const auto at : {2,4,10,26}) store(output, at, source.be16(at));
        for (const auto at : {12,28}) store(output, at, source.be32(at));
    }
}
}
