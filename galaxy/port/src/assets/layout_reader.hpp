#pragma once
#include "assets/byte_view.hpp"
#include <cmath>
#include <string>
#include <vector>

namespace galaxy::assets::layout_reader {
inline void require(bool value, const char* why) { if (!value) throw AssetError(why); }
inline float real(ByteView b, std::size_t at) {
    auto v = b.be_float(at); require(std::isfinite(v), "nonfinite layout value"); return v;
}
inline std::string fixed(ByteView b, std::size_t at, std::size_t count) {
    auto s = b.subview(at, count);
    auto end = static_cast<const std::uint8_t*>(std::memchr(s.data(), 0, count));
    return {reinterpret_cast<const char*>(s.data()), end ? std::size_t(end - s.data()) : count};
}
inline std::string name(ByteView b, std::size_t at) {
    b.check(at, 1); return std::string(b.cstring(at, b.size() - at));
}
inline std::int16_t signed16(std::uint16_t v) { return v <= 0x7fff ? v : std::int32_t(v) - 0x10000; }
struct Block { std::uint32_t kind; std::size_t offset; ByteView bytes; };
inline std::vector<Block> blocks(ByteView b, std::uint32_t signature) {
    b.check(0, 16);
    require(b.be32(0) == signature && b.be16(4) == 0xfeff, "invalid layout resource signature/order");
    require(b.be16(6) >= 8 && b.be16(6) <= 10, "unsupported layout resource version");
    require(b.be32(8) == b.size() && b.be16(12) == 16, "layout resource length/header mismatch");
    auto count = b.be16(14); require(count != 0, "empty layout resource");
    require(count <= (b.size() - 16) / 8, "layout block count outside resource");
    std::vector<Block> result; result.reserve(count);
    std::size_t at = 16;
    for (std::size_t i = 0; i < count; ++i) {
        b.check(at, 8); auto size = b.be32(at + 4);
        require(size >= 8 && size % 4 == 0, "invalid layout block length");
        result.push_back({b.be32(at), at, b.subview(at, size)}); at += size;
    }
    require(at == b.size(), "layout trailing bytes"); return result;
}
inline std::size_t relative(ByteView b, std::size_t base, std::size_t field, std::size_t minimum) {
    auto offset = b.be32(field); require(offset >= minimum, "layout offset overlaps record header");
    auto at = checked_add(base, offset); b.check(at, 1); return at;
}
} // namespace galaxy::assets::layout_reader
