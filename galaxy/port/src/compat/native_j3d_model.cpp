#include "compat/native_j3d_model.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/J3DGraphLoader/J3DJointFactory.hpp>
#include <JSystem/J3DGraphLoader/J3DMaterialFactory.hpp>
#include <JSystem/J3DGraphLoader/J3DModelLoader.hpp>
#include <JSystem/J3DGraphLoader/J3DShapeFactory.hpp>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>

#undef gx

namespace galaxy::compat {
namespace {
using assets::AssetError;
using assets::ByteView;
using gx::SourceEncoding;
constexpr std::uint32_t tag(char a, char b, char c, char d) {
    return std::uint32_t(std::uint8_t(a)) << 24 | std::uint32_t(std::uint8_t(b)) << 16 |
           std::uint32_t(std::uint8_t(c)) << 8 | std::uint8_t(d);
}
constexpr auto inf = tag('I', 'N', 'F', '1'), vtx = tag('V', 'T', 'X', '1'), evp = tag('E', 'V', 'P', '1'),
               drw = tag('D', 'R', 'W', '1'), jnt = tag('J', 'N', 'T', '1'), shp = tag('S', 'H', 'P', '1'),
               mat = tag('M', 'A', 'T', '3'), mdl = tag('M', 'D', 'L', '3'), tex = tag('T', 'E', 'X', '1');
void require(bool value, const char *why) {
    if (!value)
        throw AssetError(why);
}
struct Block {
    std::uint32_t kind;
    std::size_t at;
    ByteView data;
    std::size_t header;
};
struct Decoder {
    ByteView input;
    NativeModelResource &output;
    std::vector<std::uint8_t> converted;
    std::map<std::uint32_t, Block> blocks;
    explicit Decoder(ByteView b, NativeModelResource &out)
        : input(b), output(out), converted((b.size() + 1) / 2) {}
    void scalar(std::size_t at, unsigned width) {
        input.check(at, width);
        require(at % width == 0, "unaligned J3D numeric field");
        auto index = at / 2;
        if (converted[index]) {
            require(converted[index] == width, "overlapping J3D numeric schemas");
            return;
        }
        if (width == 4) {
            require(!converted[index + 1], "overlapping J3D numeric schemas");
            converted[index + 1] = 1;
            auto n = input.be32(at);
            std::memcpy(static_cast<std::uint8_t *>(output.data()) + at, &n, 4);
        } else {
            auto n = input.be16(at);
            std::memcpy(static_cast<std::uint8_t *>(output.data()) + at, &n, 2);
        }
        converted[index] = width;
    }
    void half(const Block &b, std::size_t at) { scalar(b.at + at, 2); }
    void word(const Block &b, std::size_t at) { scalar(b.at + at, 4); }
    std::size_t offset(const Block &b, unsigned field) {
        auto n = b.data.be32(field);
        word(b, field);
        if (n)
            require(n >= b.header && n < b.data.size(), "J3D offset outside block payload");
        return n;
    }
    std::size_t end(const Block &b, std::size_t at) const {
        auto stop = b.data.size();
        for (std::size_t p = (b.kind == vtx ? 8 : b.kind == inf ? 20 : 12); p < b.header; p += 4) {
            auto n = b.data.be32(p);
            if (b.kind == mat && p == 24 && static_cast<std::uintptr_t>(n) - b.data.be32(20) <= 4)
                continue;
            if (n > at && n < stop)
                stop = n;
        }
        return stop;
    }
    std::size_t region(const Block &b, unsigned field, std::size_t count, std::size_t stride,
                       unsigned align = 1) {
        auto at = offset(b, field);
        if (!count)
            return at;
        // Exported tables can share records with other offset fields.
        if (!at || at % align != 0 || count > (b.data.size() - at) / stride)
            throw AssetError("J3D " + std::string(reinterpret_cast<const char *>(b.data.data()), 4) +
                             " table outside payload at offset field " + std::to_string(field));
        return at;
    }
    void source(const Block &b, std::size_t at, std::size_t bytes, SourceEncoding encoding) {
        if (!bytes)
            return;
        b.data.check(at, bytes);
        ModelSourceRegion n{b.at + at, bytes, encoding};
        for (auto old : output.regions) {
            if (old.offset == n.offset && old.bytes == bytes && old.encoding == encoding)
                return;
            require(n.offset >= old.offset + old.bytes || old.offset >= n.offset + bytes,
                    "overlapping J3D GPU sources");
        }
        output.regions.push_back(n);
    }
    std::size_t count(std::uint32_t type) const {
        auto i = blocks.find(type);
        return i == blocks.end() ? 0 : i->second.data.be16(8);
    }
    std::size_t names(const Block &b, unsigned field, std::size_t minimum) {
        auto at = offset(b, field);
        if (!at)
            return 0;
        b.data.check(at, 4);
        auto n = b.data.be16(at);
        require(n >= minimum, "J3D name table shorter than object table");
        half(b, at);
        half(b, at + 2);
        b.data.check(at + 4, std::size_t(n) * 4);
        for (unsigned i = 0; i < n; ++i) {
            auto p = at + 4 + i * 4;
            auto off = b.data.be16(p + 2);
            require(off >= 4 + std::size_t(n) * 4 && off < end(b, at) - at, "J3D name offset outside table");
            (void)b.data.cstring(at + off, end(b, at) - at - off);
            half(b, p);
            half(b, p + 2);
        }
        return n;
    }
    std::size_t indices(const Block &b, unsigned field, std::size_t n) {
        auto at = region(b, field, n, 2, 2);
        std::size_t maximum = 0;
        for (std::size_t i = 0; i < n; ++i) {
            maximum = std::max(maximum, std::size_t(b.data.be16(at + i * 2)) + 1);
            half(b, at + i * 2);
        }
        return maximum;
    }
    void information(const Block &b) {
        half(b, 8);
        word(b, 12);
        word(b, 16);
        auto at = offset(b, 20);
        require(at && at % 2 == 0, "missing J3D hierarchy");
        int parent = -1, current = -1;
        unsigned roots = 0;
        std::vector<std::pair<int, int>> stack;
        std::vector<bool> material(count(jnt));
        std::set<unsigned> joints, shapes;
        for (auto stop = end(b, at);; at += 4) {
            require(at <= stop && stop - at >= 4, "unterminated J3D hierarchy");
            auto type = b.data.be16(at), value = b.data.be16(at + 2);
            half(b, at);
            half(b, at + 2);
            if (!type) {
                require(stack.empty(), "unbalanced J3D hierarchy");
                break;
            }
            if (type == 1) {
                require(current >= 0 && stack.size() < 256, "invalid J3D hierarchy nesting");
                stack.emplace_back(parent, current);
                parent = current;
            } else if (type == 2) {
                require(!stack.empty(), "J3D hierarchy underflow");
                parent = stack.back().first;
                current = stack.back().second;
                stack.pop_back();
            } else if (type == 0x10) {
                require(value < count(jnt) && joints.insert(value).second,
                        "J3D hierarchy joint index/duplicate");
                if (parent < 0)
                    require(++roots == 1, "multiple J3D root joints");
                current = value;
            } else if (type == 0x11) {
                require(parent >= 0 && value < count(mat), "J3D hierarchy material parent/index");
                material[parent] = true;
            } else if (type == 0x12) {
                require(parent >= 0 && material[parent] && value < count(shp) && shapes.insert(value).second,
                        "J3D hierarchy shape material/index/duplicate");
            } else
                throw AssetError("unsupported J3D hierarchy node");
        }
        require(roots == (count(jnt) ? 1u : 0u), "missing J3D root joint");
        require(shapes.size() == count(shp), "J3D hierarchy omits shapes");
    }
    void vertices(const Block &b) {
        auto at = offset(b, 8);
        require(at && at % 4 == 0, "missing J3D vertex format table");
        struct Format {
            unsigned count, type;
        };
        std::map<unsigned, Format> formats;
        for (auto stop = end(b, at);; at += 16) {
            require(at <= stop && stop - at >= 16, "unterminated J3D vertex formats");
            auto attr = b.data.be32(at);
            word(b, at);
            word(b, at + 4);
            word(b, at + 8);
            if (attr == 255)
                break;
            require(attr >= 9 && attr <= 20 &&
                        formats.emplace(attr, Format{b.data.be32(at + 4), b.data.be32(at + 8)}).second,
                    "invalid/duplicate J3D vertex attribute");
        }
        for (unsigned field = 12; field < 64; field += 4) {
            auto start = offset(b, field);
            if (!start)
                continue;
            auto attr = field == 12   ? 9
                        : field <= 20 ? 10
                        : field <= 28 ? 11 + (field - 24) / 4
                                      : 13 + (field - 32) / 4;
            auto f = formats.find(attr);
            require(f != formats.end(), "vertex array has no J3D format");
            auto type = f->second.type;
            unsigned unit;
            if (attr == 11 || attr == 12) {
                require(type <= 5, "invalid J3D vertex color format");
                unit = (type == 0 || type == 3) ? 2 : 1;
            } else {
                require(type <= 4, "invalid J3D numeric vertex format");
                unit = type == 4 ? 4 : type >= 2 ? 2 : 1;
            }
            auto bytes = end(b, start) - start;
            require(start % unit == 0, "unaligned J3D vertex array");
            bytes -= bytes % unit;
            if (unit > 1)
                for (std::size_t p = 0; p < bytes; p += unit)
                    scalar(b.at + start + p, unit);
            source(b, start, bytes,
                   unit == 1   ? SourceEncoding::canonical_big_endian
                   : unit == 2 ? SourceEncoding::native_u16
                   : type == 4 ? SourceEncoding::native_f32
                               : SourceEncoding::native_u32);
        }
    }
    void envelope(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        auto sizes = region(b, 12, n, 1);
        std::size_t total = 0;
        for (unsigned i = 0; i < n; ++i)
            total += b.data.u8(sizes + i);
        auto ix = region(b, 16, total, 2);
        auto aligned = (ix + 1) & ~std::size_t{1};
        if (total) {
            require(aligned <= end(b, ix) && total <= (end(b, ix) - aligned) / 2,
                    "no alignment padding for J3D envelope indices");
            auto native_offset = static_cast<std::uint32_t>(aligned);
            std::memcpy(static_cast<std::uint8_t *>(output.data()) + b.at + 16, &native_offset, 4);
        }
        for (std::size_t i = 0; i < total; ++i) {
            auto value = b.data.be16(ix + 2 * i);
            require(value < count(jnt), "envelope joint index");
            auto destination = b.at + aligned + 2 * i;
            require(!converted[destination / 2], "overlapping J3D envelope indices");
            converted[destination / 2] = 2;
            std::memcpy(static_cast<std::uint8_t *>(output.data()) + destination, &value, 2);
        }
        auto weights = region(b, 20, total, 4, 4);
        for (std::size_t i = 0; i < total; ++i)
            word(b, weights + 4 * i);
        auto matrices = offset(b, 24);
        if (matrices) {
            auto bytes = end(b, matrices) - matrices;
            require(matrices % 4 == 0 && bytes >= count(jnt) * 48, "short J3D inverse-joint matrix table");
            for (std::size_t p = 0; p + 4 <= bytes; p += 4)
                word(b, matrices + p);
        }
    }
    void draws(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        require(n >= count(evp), "draw table smaller than envelopes");
        auto flags = region(b, 12, n, 1), ix = region(b, 16, n, 2, 2);
        for (unsigned i = 0; i < n; ++i) {
            auto flag = b.data.u8(flags + i);
            require(flag <= 1 && b.data.be16(ix + 2 * i) < (flag ? count(evp) : count(jnt)),
                    "J3D draw matrix index");
            half(b, ix + 2 * i);
        }
    }
    void joints(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        auto records = indices(b, 16, n);
        auto at = region(b, 12, records, 64, 4);
        names(b, 20, n);
        for (std::size_t i = 0; i < records; ++i) {
            auto p = at + i * 64;
            half(b, p);
            require(b.data.u8(p + 2) == 0 || b.data.u8(p + 2) == 1 || b.data.u8(p + 2) == 255,
                    "invalid J3D scale compensation");
            for (unsigned k = 4; k < 16; k += 4)
                word(b, p + k);
            for (unsigned k = 16; k < 22; k += 2)
                half(b, p + k);
            for (unsigned k = 24; k < 64; k += 4)
                word(b, p + k);
        }
    }
    void shapes(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        auto records = indices(b, 16, n), at = region(b, 12, records, 40, 4);
        names(b, 20, n);
        auto desc = offset(b, 24), mtx = offset(b, 28), dl = offset(b, 32), mi = offset(b, 36),
             di = offset(b, 40);
        require(desc && mtx && dl && mi && di, "missing J3D shape tables");
        for (std::size_t i = 0; i < records; ++i) {
            auto p = at + i * 40;
            require(b.data.u8(p) <= 3, "unsupported J3D shape matrix type");
            for (unsigned k = 2; k < 10; k += 2)
                half(b, p + k);
            for (unsigned k = 12; k < 40; k += 4)
                word(b, p + k);
            auto groups = b.data.be16(p + 2);
            auto vcd = desc + b.data.be16(p + 4);
            auto matrix = b.data.be16(p + 6), draw = b.data.be16(p + 8);
            require(vcd % 4 == 0 && vcd >= desc && vcd < end(b, desc), "shape vertex descriptor index");
            for (auto q = vcd;; q += 8) {
                require(q <= end(b, desc) && end(b, desc) - q >= 8, "unterminated shape vertex descriptors");
                auto attr = b.data.be32(q);
                word(b, q);
                word(b, q + 4);
                if (attr == 255)
                    break;
                require(attr <= 25 && b.data.be32(q + 4) <= 3, "invalid shape vertex descriptor");
            }
            require(matrix <= ((end(b, mi) - mi) / 8) && groups <= (end(b, mi) - mi) / 8 - matrix,
                    "shape matrix groups outside table");
            require(draw <= ((end(b, di) - di) / 8) && groups <= (end(b, di) - di) / 8 - draw,
                    "shape draw groups outside table");
            for (unsigned k = 0; k < groups; ++k) {
                auto m = mi + (matrix + k) * 8, d = di + (draw + k) * 8;
                auto used = b.data.be16(m + 2);
                auto first = b.data.be32(m + 4);
                require(first <= (end(b, mtx) - mtx) / 2 && used <= (end(b, mtx) - mtx) / 2 - first,
                        "shape matrix references outside table");
                half(b, m);
                half(b, m + 2);
                word(b, m + 4);
                for (unsigned j = 0; j < used; ++j) {
                    auto q = mtx + (first + j) * 2;
                    auto v = b.data.be16(q);
                    require(v == 65535 || v < count(drw), "shape draw matrix index");
                    half(b, q);
                }
                auto bytes = b.data.be32(d), start = b.data.be32(d + 4);
                require(start <= end(b, dl) - dl && bytes <= end(b, dl) - dl - start,
                        "shape display list outside table");
                word(b, d);
                word(b, d + 4);
                source(b, dl + start, bytes, SourceEncoding::canonical_big_endian);
            }
        }
    }
    void textures(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        auto at = region(b, 12, n, 32, 4);
        names(b, 16, n);
        for (unsigned i = 0; i < n; ++i) {
            auto p = at + i * 32;
            auto format = b.data.u8(p);
            auto w = b.data.be16(p + 2), h = b.data.be16(p + 4), pal = b.data.be16(p + 10);
            require(w && h && w <= 1024 && h <= 1024, "invalid model texture dimensions");
            unsigned tw = 4, th = 4, tb = 32;
            switch (format) {
            case 0:
            case 8:
            case 14:
                tw = 8;
                th = 8;
                break;
            case 1:
            case 2:
            case 9:
                tw = 8;
                break;
            case 3:
            case 4:
            case 5:
            case 10:
                break;
            case 6:
                tb = 64;
                break;
            default:
                throw AssetError("unsupported J3D texture format");
            }
            require(b.data.u8(p + 6) <= 2 && b.data.u8(p + 7) <= 2 && b.data.u8(p + 20) <= 5 &&
                        b.data.u8(p + 21) <= 1,
                    "invalid model texture sampler");
            for (unsigned k : {16u, 17u, 18u})
                require(b.data.u8(p + k) <= 1, "invalid model texture boolean");
            auto levels = b.data.u8(p + 24);
            require(levels && levels <= 11, "invalid model texture level count");
            std::size_t image_bytes = 0;
            unsigned x = w, y = h;
            for (unsigned level = 0; level < levels; ++level) {
                image_bytes += ((x + tw - 1) / tw) * ((y + th - 1) / th) * tb;
                x = std::max(1u, x / 2);
                y = std::max(1u, y / 2);
            }
            auto image = p + std::size_t(b.data.be32(p + 28));
            require(image >= p + 32 && image % 32 == 0, "invalid model image offset");
            source(b, image, image_bytes, SourceEncoding::canonical_big_endian);
            bool indexed = format == 8 || format == 9 || format == 10;
            require(indexed == (pal != 0), "model texture palette mismatch");
            if (pal) {
                require(pal <= 16384 && b.data.u8(p + 9) <= 2, "invalid model palette");
                auto palette = p + std::size_t(b.data.be32(p + 12));
                require(palette >= p + 32 && palette % 32 == 0, "invalid model palette offset");
                source(b, palette, std::size_t(pal) * 2, SourceEncoding::canonical_big_endian);
            }
            for (unsigned k : {2u, 4u, 10u, 26u})
                half(b, p + k);
            word(b, p + 12);
            word(b, p + 28);
        }
    }
    void material(const Block &b);
    void display_material(const Block &b) {
        auto n = b.data.be16(8);
        half(b, 8);
        require(n == count(mat), "material and display-list counts disagree");
        auto init = region(b, 12, n, 8, 4), patch = region(b, 16, n, 16, 2), current = region(b, 20, n, 8, 4);
        (void)region(b, 24, n, 1);
        (void)offset(b, 28);
        names(b, 32, n);
        for (unsigned i = 0; i < n; ++i) {
            auto p = init + i * 8, start = p + std::size_t(b.data.be32(p));
            auto bytes = b.data.be32(p + 4);
            require(start >= b.header && start % 32 == 0 && bytes && bytes % 32 == 0,
                    "invalid material display list geometry");
            source(b, start, bytes, SourceEncoding::canonical_big_endian);
            word(b, p);
            word(b, p + 4);
            for (unsigned k = 0; k < 12; k += 2) {
                auto off = b.data.be16(patch + i * 16 + k);
                require(off == 65535 || off < bytes, "material patch offset outside display list");
                half(b, patch + i * 16 + k);
            }
            word(b, current + i * 8);
            word(b, current + i * 8 + 4);
        }
    }
    void run() {
        input.check(0, 32);
        require(input.size() <= 32u * 1024u * 1024u && input.be32(0) == tag('J', '3', 'D', '2') &&
                    input.be32(8) == input.size(),
                "invalid J3D model header/length");
        auto type = input.be32(4);
        require(type == tag('b', 'm', 'd', '3') || type == tag('b', 'd', 'l', '4') ||
                    type == tag('b', 'd', 'l', '3') || type == tag('b', 'm', 't', '3'),
                "unsupported J3D model version");
        auto n = input.be32(12);
        require(n && n <= 16, "invalid J3D block count");
        for (unsigned p = 0; p < 16; p += 4)
            scalar(p, 4);
        std::size_t at = 32;
        for (unsigned i = 0; i < n; ++i) {
            input.check(at, 8);
            auto kind = input.be32(at), bytes = input.be32(at + 4);
            std::size_t header;
            switch (kind) {
            case inf:
                header = 24;
                break;
            case vtx:
                header = 64;
                break;
            case evp:
                header = 28;
                break;
            case drw:
                header = 20;
                break;
            case jnt:
                header = 24;
                break;
            case shp:
                header = 44;
                break;
            case mat:
                header = 132;
                break;
            case mdl:
                header = 36;
                break;
            case tex:
                header = 20;
                break;
            default:
                throw AssetError("unsupported J3D model block");
            }
            require(bytes >= header && bytes % 4 == 0, "invalid J3D block extent");
            auto b = Block{kind, at, input.subview(at, bytes), header};
            require(blocks.emplace(kind, b).second, "duplicate J3D model block");
            word(b, 0);
            word(b, 4);
            at += bytes;
        }
        require(at == input.size(), "J3D trailing bytes");
        bool table = type == tag('b', 'm', 't', '3');
        require(blocks.count(mat) && blocks.count(tex), "missing J3D materials/textures");
        if (!table) {
            for (auto kind : {inf, vtx, evp, drw, jnt, shp})
                require(blocks.count(kind), "missing J3D model block");
            require(blocks.at(inf).at < blocks.at(vtx).at && blocks.at(evp).at < blocks.at(drw).at &&
                        blocks.at(vtx).at < blocks.at(shp).at && blocks.at(jnt).at < blocks.at(shp).at,
                    "unsupported J3D dependency order");
        }
        if (blocks.count(mdl))
            require(blocks.at(mat).at < blocks.at(mdl).at, "material display lists precede materials");
        for (const auto &[kind, b] : blocks) {
            switch (kind) {
            case inf:
                information(b);
                break;
            case vtx:
                vertices(b);
                break;
            case evp:
                envelope(b);
                break;
            case drw:
                draws(b);
                break;
            case jnt:
                joints(b);
                break;
            case shp:
                shapes(b);
                break;
            case mat:
                material(b);
                break;
            case mdl:
                display_material(b);
                break;
            case tex:
                textures(b);
                break;
            }
        }
    }
};
void Decoder::material(const Block &b) {
    auto n = b.data.be16(8);
    half(b, 8);
    auto records = indices(b, 16, n), at = region(b, 12, records, 332, 4);
    names(b, 20, n);
    struct Table {
        unsigned field, stride, align;
        std::size_t needed = 0;
    };
    std::map<unsigned, Table> tables;
    for (auto t : {Table{28, 4, 4},  Table{32, 4, 1},  Table{36, 1, 1},   Table{40, 8, 1},   Table{44, 4, 1},
                   Table{48, 52, 4}, Table{52, 1, 1},  Table{56, 4, 2},   Table{64, 100, 4}, Table{72, 2, 2},
                   Table{76, 4, 1},  Table{80, 8, 2},  Table{84, 4, 1},   Table{88, 1, 1},   Table{92, 20, 1},
                   Table{96, 4, 1},  Table{100, 4, 1}, Table{104, 44, 4}, Table{108, 8, 1},  Table{112, 4, 1},
                   Table{116, 4, 1}, Table{120, 1, 1}, Table{124, 1, 1},  Table{128, 16, 4}})
        tables.emplace(t.field, t);
    auto reference = [&](unsigned field, unsigned index, unsigned sentinel) {
        if (index != sentinel)
            tables.at(field).needed = std::max(tables.at(field).needed, std::size_t(index) + 1);
    };
    for (std::size_t i = 0; i < records; ++i) {
        auto p = at + i * 332;
        for (auto entry :
             {std::pair<unsigned, unsigned>{1, 28}, {2, 36}, {3, 52}, {4, 88}, {5, 120}, {6, 116}, {7, 124}})
            reference(entry.second, b.data.u8(p + entry.first), 255);
        require(b.data.u8(p + 4) != 255, "missing J3D TEV stage count");
        auto refs = [&](unsigned start, unsigned count, unsigned field) {
            for (unsigned j = 0; j < count; ++j) {
                auto q = p + start + j * 2;
                reference(field, b.data.be16(q), 65535);
                half(b, q);
            }
        };
        refs(8, 2, 32);
        refs(12, 4, 40);
        refs(20, 2, 44);
        refs(40, 8, 56);
        refs(72, 8, 64);
        refs(132, 8, 72);
        refs(148, 4, 84);
        refs(188, 16, 76);
        refs(220, 4, 80);
        refs(228, 16, 92);
        refs(260, 16, 96);
        refs(292, 4, 100);
        refs(324, 1, 104);
        refs(326, 1, 108);
        refs(328, 1, 112);
        refs(330, 1, 128);
    }
    for (const auto &[field, t] : tables) {
        auto p = region(b, field, t.needed, t.stride, t.align);
        for (std::size_t i = 0; i < t.needed; ++i) {
            auto q = p + i * t.stride;
            switch (field) {
            case 28:
                require(b.data.be32(q) <= 3, "invalid J3D cull mode");
                word(b, q);
                break;
            case 36:
                require(b.data.u8(q) <= 2, "invalid J3D channel count");
                break;
            case 52:
                require(b.data.u8(q) <= 8, "invalid J3D texture generator count");
                break;
            case 88:
                require(b.data.u8(q) && b.data.u8(q) <= 16, "invalid J3D TEV stage count");
                break;
            case 48:
                for (unsigned k = 0; k < 52; k += 4)
                    if (k != 24)
                        word(b, q + k);
                break;
            case 64:
                for (unsigned k = 4; k < 24; k += 4)
                    word(b, q + k);
                half(b, q + 24);
                for (unsigned k = 28; k < 100; k += 4)
                    word(b, q + k);
                break;
            case 72:
                require(b.data.be16(q) == 65535 || b.data.be16(q) < count(tex),
                        "material texture number outside texture table");
                half(b, q);
                break;
            case 80:
                for (unsigned k = 0; k < 8; k += 2)
                    half(b, q + k);
                break;
            case 104:
                half(b, q + 2);
                for (unsigned k = 4; k < 20; k += 4)
                    word(b, q + k);
                for (unsigned k = 24; k < 44; k += 2)
                    half(b, q + k);
                break;
            case 128:
                for (unsigned k = 4; k < 16; k += 4)
                    word(b, q + k);
                break;
            case 120:
            case 124:
                require(b.data.u8(q) <= 1, "invalid J3D boolean material state");
                break;
            default:
                break;
            }
        }
    }
    auto indirect = offset(b, 24);
    if (indirect && static_cast<std::uintptr_t>(indirect) - b.data.be32(20) > 4) {
        require(n <= (b.data.size() - indirect) / 312, "short J3D indirect material table");
        for (unsigned i = 0; i < n; ++i) {
            auto p = indirect + i * 312;
            require(b.data.u8(p) <= 1 && b.data.u8(p + 1) <= 3, "unsupported J3D indirect material count");
            for (unsigned m = 0; m < 3; ++m)
                for (unsigned k = 0; k < 24; k += 4)
                    word(b, p + 20 + m * 28 + k);
        }
    }
    (void)offset(b, 60);
    (void)offset(b, 68);
}
static_assert(sizeof(J3DModelInfoBlock) == 24 && sizeof(J3DVertexBlock) == 64 &&
              sizeof(J3DEnvelopeBlock) == 28 && sizeof(J3DDrawBlock) == 20);
static_assert(sizeof(J3DJointBlock) == 24 && sizeof(J3DShapeBlock) == 44 && sizeof(J3DMaterialBlock) == 132 &&
              sizeof(J3DTextureBlock) == 20 && sizeof(J3DMaterialDLBlock) == 36);
static_assert(sizeof(J3DJointInitData) == 64 && sizeof(J3DShapeInitData) == 40 &&
              sizeof(J3DMaterialInitData) == 332 && sizeof(J3DIndInitData) == 312);
} // namespace
std::shared_ptr<NativeModelResource> native_model_resource(assets::ByteView input) {
    require(input.size() >= 32 && input.size() <= 32u * 1024u * 1024u, "invalid native model extent");
    auto result = std::make_shared<NativeModelResource>();
    HostAllocationScope payload;
    result->bytes = input.size();
    result->words.resize((input.size() + 7) / 8);
    std::memcpy(result->data(), input.data(), input.size());
    Decoder(input, *result).run();
    return result;
}
void bind_native_model_sources(NativeModelResource &resource) {
    HostAllocationScope payload;
    require(resource.sources.empty(), "native model sources already bound");
    std::vector<gx::NativeSource> sources;
    sources.reserve(resource.regions.size());
    for (auto region : resource.regions) {
        sources.push_back(
            gx::register_bound_source(static_cast<const std::uint8_t *>(resource.data()) + region.offset,
                                      region.bytes, region.encoding));
        require(bool(sources.back()), "native model GPU registration failed");
    }
    resource.sources = std::move(sources);
}
} // namespace galaxy::compat
