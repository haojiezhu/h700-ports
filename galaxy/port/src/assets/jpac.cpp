#include "assets/jpac.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>

namespace galaxy::assets {
namespace {
constexpr std::uint32_t tag(char a, char b, char c, char d) {
    return (std::uint32_t(a) << 24) | (std::uint32_t(b) << 16) | (std::uint32_t(c) << 8) | std::uint32_t(d);
}
constexpr auto bem = tag('B', 'E', 'M', '1'), bsp = tag('B', 'S', 'P', '1'), esp = tag('E', 'S', 'P', '1'),
               ssp = tag('S', 'S', 'P', '1'), etx = tag('E', 'T', 'X', '1'), fld = tag('F', 'L', 'D', '1'),
               kfa = tag('K', 'F', 'A', '1'), tdb = tag('T', 'D', 'B', '1'), tex = tag('T', 'E', 'X', '1');
void require(bool value, const char *reason) {
    if (!value)
        throw AssetError(reason);
}
int signed16(ByteView b, std::size_t at) {
    const auto v = b.be16(at);
    return v < 32768 ? int(v) : int(v) - 65536;
}
template <class Word, class Half> void scalars(const JpacBlock &block, Word word, Half half) {
    const auto b = block.source;
    word(4);
    auto words = [&](unsigned begin, unsigned end) {
        for (auto at = begin; at < end; at += 4)
            word(at);
    };
    auto halves = [&](unsigned begin, unsigned end) {
        for (auto at = begin; at < end; at += 2)
            half(at);
    };
    switch (block.kind) {
    case bem:
        words(8, 0x68);
        halves(0x68, 0x78);
        break;
    case bsp:
        word(8);
        half(12);
        half(14);
        word(16);
        word(20);
        half(24);
        half(36);
        if (b.be32(8) & 0x01000000)
            words(0x34, 0x5c);
        for (auto entry : {std::array<unsigned, 3>{12, 34, 2}, std::array<unsigned, 3>{14, 35, 8}})
            if (b.u8(33) & entry[2])
                for (unsigned i = 0; i < b.u8(entry[1]); ++i)
                    half(b.be16(entry[0]) + i * 6);
        break;
    case esp:
        words(8, 0x28);
        half(0x28);
        half(0x2a);
        words(0x2c, 0x60);
        break;
    case ssp:
        words(8, 0x34);
        word(0x3c);
        half(0x40);
        half(0x42);
        half(0x46);
        break;
    case etx:
        words(8, 0x24);
        break;
    case fld:
        words(8, 0x40);
        break;
    case kfa:
        words(12, 12 + unsigned(b.u8(9)) * 16);
        break;
    case tdb:
        halves(8, 8 + unsigned(b.be32(4) - 8) / 2 * 2);
        break;
    default:
        throw AssetError("unsupported JPAC block");
    }
}
void check_shape(std::uint32_t flags) { require((flags & 15) <= 10, "invalid JPAC particle shape"); }
void validate(JpacBlock block) {
    auto b = block.source;
    switch (block.kind) {
    case bem:
        b.check(0, 0x7c);
        require(((b.be32(8) >> 8) & 7) <= 6, "invalid JPAC volume type");
        break;
    case bsp: {
        b.check(0, 0x34);
        const auto flags = b.be32(8);
        check_shape(flags);
        const auto blend = b.be16(24);
        require((blend & 3) < 3 && ((blend >> 2) & 15) < 10 && ((blend >> 6) & 15) < 10 &&
                    ((flags >> 15) & 7) < 6,
                "invalid JPAC blend/TEV selector");
        if (flags & 0x01000000)
            b.check(0x34, 0x28);
        if (b.u8(30) & 1) {
            require(b.u8(31) && ((b.u8(30) >> 2) & 7) <= 4, "invalid JPAC texture animation");
            b.check(0x34 + ((flags & 0x01000000) ? 0x28 : 0), b.u8(31));
        }
        for (auto entry : {std::array<unsigned, 3>{12, 34, 2}, std::array<unsigned, 3>{14, 35, 8}})
            if (b.u8(33) & entry[2]) {
                const auto offset = signed16(b, entry[0]), frames = signed16(b, 36);
                const auto count = b.u8(entry[1]);
                require(offset >= 0x34 && offset % 2 == 0 && count && frames >= 0 && frames < 32767 &&
                            ((b.u8(33) >> 4) & 7) <= 4,
                        "invalid JPAC color animation");
                b.check(offset, std::size_t(count) * 6);
                int previous = -1;
                for (unsigned i = 0; i < count; ++i) {
                    const auto frame = signed16(b, offset + i * 6);
                    require(frame > previous, "invalid JPAC color key order");
                    previous = frame;
                }
            }
        break;
    }
    case esp:
        b.check(0, 0x60);
        break;
    case ssp:
        b.check(0, 0x48);
        check_shape(b.be32(8));
        break;
    case etx:
        b.check(0, 0x28);
        break;
    case fld:
        b.check(0, 0x44);
        require((b.be32(8) & 15) <= 8, "invalid JPAC field type");
        break;
    case kfa: {
        b.check(0, 12);
        const auto count = b.u8(9);
        require(count, "empty JPAC key animation");
        b.check(12, std::size_t(count) * 16);
        float previous = -1;
        for (unsigned i = 0; i < count; ++i) {
            const auto time = b.be_float(12 + i * 16);
            require(std::isfinite(time) && time >= 0 && time > previous && time < float(INT32_MAX - 1),
                    "invalid JPAC key time");
            previous = time;
            for (unsigned j = 1; j < 4; ++j)
                require(std::isfinite(b.be_float(12 + i * 16 + j * 4)), "invalid JPAC key value");
        }
        break;
    }
    case tdb:
        break;
    default:
        throw AssetError("unsupported JPAC block");
    }
}
void texture_indices(const JpacResource &resource, std::size_t total) {
    const JpacBlock *table = nullptr;
    for (const auto &b : resource.blocks)
        if (b.kind == tdb)
            table = &b;
    require(!resource.textures || table, "missing JPAC texture table");
    if (table) {
        table->source.check(8, std::size_t(resource.textures) * 2);
        for (unsigned i = 0; i < resource.textures; ++i)
            require(table->source.be16(8 + i * 2) < total, "JPAC texture index outside archive");
    }
    for (const auto &block : resource.blocks) {
        const auto b = block.source;
        auto index = [&](unsigned value) {
            require(value < resource.textures, "JPAC local texture index outside table");
        };
        if (block.kind == bsp) {
            index(b.u8(32));
            if (b.u8(30) & 1) {
                const auto start = 0x34 + ((b.be32(8) & 0x01000000) ? 0x28 : 0);
                for (unsigned i = 0; i < b.u8(31); ++i)
                    index(b.u8(start + i));
            }
        }
        if (block.kind == ssp)
            index(b.u8(0x45));
        if (block.kind == etx) {
            if (b.be32(8) & 1)
                index(b.u8(0x25));
            if (b.be32(8) & 0x100)
                index(b.u8(0x26));
        }
    }
}
}
Jpac::Jpac(ByteView b) {
    b.check(0, 16);
    require(b.size() <= 32u * 1024u * 1024u && !std::memcmp(b.data(), "JPAC2-10", 8),
            "unsupported JPAC archive");
    const auto resource_count = b.be16(8), texture_count = b.be16(10);
    const std::size_t texture_start = b.be32(12);
    require(resource_count && texture_start >= 16 && texture_start <= b.size() && texture_start % 4 == 0,
            "invalid JPAC header");
    require(resource_count <= (texture_start - 16) / 8 && texture_count <= (b.size() - texture_start) / 64,
            "invalid JPAC record counts");
    resources.reserve(resource_count);
    textures.reserve(texture_count);
    std::set<std::uint16_t> ids;
    std::size_t offset = 16;
    for (unsigned i = 0; i < resource_count; ++i) {
        require(offset <= texture_start && texture_start - offset >= 8, "truncated JPAC resource");
        JpacResource resource{b.be16(offset), b.u8(offset + 4), b.u8(offset + 5), b.u8(offset + 6), {}};
        require(ids.insert(resource.id).second, "duplicate JPAC resource identity");
        const auto count = b.be16(offset + 2);
        offset += 8;
        require(count <= (texture_start - offset) / 8, "invalid JPAC block count");
        resource.blocks.reserve(count);
        unsigned fields = 0, keys = 0;
        std::set<std::uint32_t> singletons;
        for (unsigned j = 0; j < count; ++j) {
            require(offset <= texture_start && texture_start - offset >= 8, "truncated JPAC block");
            const auto kind = b.be32(offset), size = b.be32(offset + 4);
            require(size >= 8 && size % 4 == 0 && size <= texture_start - offset,
                    "invalid JPAC block extent");
            JpacBlock block{kind, b.subview(offset, size)};
            validate(block);
            if (kind == fld)
                ++fields;
            else if (kind == kfa)
                ++keys;
            else
                require(singletons.insert(kind).second, "duplicate JPAC singleton block");
            if (kind == tdb)
                require(size >= 8 + std::size_t(resource.textures) * 2, "truncated JPAC texture table");
            resource.blocks.push_back(block);
            offset += size;
        }
        require(fields == resource.fields && keys == resource.keys && singletons.count(bem) &&
                    singletons.count(bsp),
                "inconsistent JPAC resource blocks");
        texture_indices(resource, texture_count);
        resources.push_back(std::move(resource));
    }
    require(offset <= texture_start, "JPAC resources overlap textures");
    offset = texture_start;
    for (unsigned i = 0; i < texture_count; ++i) {
        b.check(offset, 64);
        require(b.be32(offset) == tex, "invalid JPAC texture record");
        const auto size = b.be32(offset + 4);
        require(size >= 64 && size % 4 == 0, "invalid JPAC texture size");
        auto source = b.subview(offset, size);
        const auto *name = reinterpret_cast<const char *>(source.data() + 12);
        std::size_t length = 0;
        while (length < 20 && name[length])
            ++length;
        require(length, "empty JPAC texture name");
        textures.push_back({source, {name, length}});
        offset += size;
    }
    require(offset == b.size(), "unexpected JPAC trailing data");
}
std::vector<std::uint32_t> JpacBlock::native_words() const {
    std::vector<std::uint32_t> output((source.size() + 3) / 4);
    std::memcpy(output.data(), source.data(), source.size());
    auto *data = reinterpret_cast<std::uint8_t *>(output.data());
    scalars(
        *this,
        [&](std::size_t at) {
            auto v = source.be32(at);
            std::memcpy(data + at, &v, 4);
        },
        [&](std::size_t at) {
            auto v = source.be16(at);
            std::memcpy(data + at, &v, 2);
        });
    return output;
}
}
