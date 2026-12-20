#include "assets/brlyt.hpp"
#include "assets/layout_reader.hpp"
#include "compat/message_tags.hpp"
#include <algorithm>

namespace galaxy::assets {
namespace {
using namespace layout_reader;
template<std::size_t N> std::array<std::uint8_t, N> raw(ByteView b, std::size_t& at) {
    auto bytes = b.subview(at, N); std::array<std::uint8_t, N> result{};
    std::copy_n(bytes.data(), N, result.data()); at += N; return result;
}
LayoutSrt srt(ByteView b, std::size_t& at) {
    LayoutSrt v{}; for (auto& e : v) { e = real(b, at); at += 4; } return v;
}
std::vector<std::string> names(ByteView b) {
    b.check(0, 12); auto count = b.be16(8); auto end = 12 + std::size_t(count) * 8;
    b.check(0, end); std::vector<std::string> result; result.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto at = 12 + i * 8;
        require(b.u8(at + 4) == 0, "unsupported layout resource name type");
        result.push_back(name(b, relative(b, 12, at, end - 12)));
        require(!result.back().empty(), "empty layout resource name");
    }
    return result;
}
std::vector<LayoutMaterial> materials(ByteView b) {
    b.check(0, 12); auto count = b.be16(8); auto table_end = 12 + std::size_t(count) * 4;
    b.check(0, table_end); std::vector<LayoutMaterial> result; result.reserve(count);
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    for (std::size_t i = 0; i < count; ++i) {
        auto begin = relative(b, 0, 12 + 4 * i, table_end); b.check(begin, 64);
        LayoutMaterial m; m.name = fixed(b, begin, 20);
        for (std::size_t j = 0; j < 12; ++j) m.tev_colors[j / 4][j % 4] = signed16(b.be16(begin + 20 + j * 2));
        std::size_t at = begin + 44;
        for (auto& col : m.konst_colors) col = raw<4>(b, at);
        m.flags = b.be32(at); at += 4;
        require((m.flags & ~0x0bffffffu) == 0, "unsupported layout material flags");
        const auto number = [&](int bit, int width) { return (m.flags >> bit) & ((1u << width) - 1); };
        for (std::size_t j = 0; j < number(0, 4); ++j) {
            auto v = raw<4>(b, at); m.textures.push_back({std::uint16_t((v[0] << 8) | v[1]), v[2], v[3]});
            require((v[2] & 0xe0) == 0 && (v[3] & 0xf8) == 0 && (v[2] & 3) <= 2 && (v[3] & 3) <= 2,
                    "invalid layout texture sampler bits");
            require((((v[2] >> 2) + 1) & 7) <= 5, "invalid layout min filter");
        }
        for (std::size_t j = 0; j < number(4, 4); ++j) m.srts.push_back(srt(b, at));
        for (std::size_t j = 0; j < number(8, 4); ++j) m.texgens.push_back(raw<4>(b, at));
        if (number(25, 1)) m.channel = raw<4>(b, at);
        if (number(27, 1)) m.material_color = raw<4>(b, at);
        if (number(12, 1)) m.swaps = raw<4>(b, at);
        for (std::size_t j = 0; j < number(13, 2); ++j) m.indirect_srts.push_back(srt(b, at));
        for (std::size_t j = 0; j < number(15, 3); ++j) m.indirect_stages.push_back(raw<4>(b, at));
        for (std::size_t j = 0; j < number(18, 5); ++j) m.tev_stages.push_back(raw<16>(b, at));
        if (number(23, 1)) m.alpha = raw<4>(b, at);
        if (number(24, 1)) m.blend = raw<4>(b, at);
        ranges.emplace_back(begin, at); result.push_back(std::move(m));
    }
    std::sort(ranges.begin(), ranges.end());
    for (std::size_t i = 1; i < ranges.size(); ++i)
        require(ranges[i - 1].second <= ranges[i].first, "overlapping layout material records");
    return result;
}
} // namespace
Brlyt::Brlyt(ByteView source) {
    auto sections = layout_reader::blocks(source, 0x524c5954);
    bool layout = false, texture_list = false, font_list = false, material_list = false, root_group = false;
    std::vector<std::size_t> parents; std::optional<std::size_t> last;
    unsigned group_depth = 0;
    for (auto section : sections) {
        auto b = section.bytes;
        switch (section.kind) {
        case 0x6c797431:
            require(!layout && panes.empty() && b.size() == 20, "invalid layout definition"); layout = true;
            require(b.u8(8) <= 1, "invalid layout origin"); centered = b.u8(8) != 0;
            size = {real(b, 12), real(b, 16)}; require(size[0] >= 0 && size[1] >= 0, "negative layout size"); break;
        case 0x74786c31:
            require(!texture_list && panes.empty(), "duplicate/late layout texture list"); texture_list = true; textures = names(b); break;
        case 0x666e6c31:
            require(!font_list && panes.empty(), "duplicate/late layout font list"); font_list = true; fonts = names(b); break;
        case 0x6d617431:
            require(!material_list && panes.empty(), "duplicate/late layout material list"); material_list = true; materials = ::galaxy::assets::materials(b); break;
        case 0x70616e31: case 0x70696331: case 0x74787431: case 0x626e6431: case 0x776e6431: {
            require(layout && !root_group, "pane outside layout tree"); b.check(0, 76);
            require(panes.empty() || !parents.empty(), "multiple layout roots");
            LayoutPane p; p.kind = section.kind; if (!parents.empty()) p.parent = parents.back();
            p.flags = b.u8(8); p.base_position = b.u8(9); p.alpha = b.u8(10);
            require(p.base_position < 9 && (p.flags & ~7u) == 0, "unsupported layout pane flags/position");
            p.name = fixed(b, 12, 16); p.user_data = fixed(b, 28, 8);
            for (std::size_t i = 0; i < 3; ++i) { p.translate[i] = real(b, 36 + 4*i); p.rotate[i] = real(b, 48 + 4*i); }
            p.scale = {real(b, 60), real(b, 64)}; p.size = {real(b, 68), real(b, 72)};
            if (p.kind == 0x70696331) {
                b.check(0, 96); p.material = b.be16(92);
                auto count = b.u8(94); b.check(96, std::size_t(count) * 32);
                require(b.size() == 96 + std::size_t(count) * 32, "picture coordinate length mismatch");
                for (std::size_t i = 0; i < 4; ++i) p.colors[i] = b.be32(76 + 4*i);
                for (std::size_t i = 0; i < count; ++i) {
                    std::array<float,8> coords{};
                    for (std::size_t j = 0; j < 8; ++j) coords[j] = real(b, 96 + 32*i + 4*j);
                    p.coordinates.push_back(coords);
                }
            } else if (p.kind == 0x74787431) {
                b.check(0, 116); p.text_buffer_bytes = b.be16(76); auto text_bytes = b.be16(78);
                p.material = b.be16(80); p.font = b.be16(82); p.text_position = b.u8(84); p.text_alignment = b.u8(85);
                require(p.text_position < 9 && p.text_alignment <= 3, "invalid textbox alignment");
                require(p.text_buffer_bytes % 2 == 0 && text_bytes % 2 == 0 && text_bytes <= p.text_buffer_bytes,
                        "invalid textbox byte lengths");
                if (text_bytes) {
                    require(text_bytes >= 2, "invalid textbox terminator length");
                    auto at = relative(b, 0, 88, 116); b.check(at, text_bytes);
                    for (std::size_t i = 0; i < text_bytes / 2; ++i) p.text.push_back(b.be16(at + 2*i));
                    require(text::validate_message(p.text.data(), p.text.size()) + 1 == p.text.size(), "textbox text length mismatch");
                }
                p.colors[0] = b.be32(92); p.colors[1] = b.be32(96);
                p.font_size = {real(b, 100), real(b, 104)}; p.char_space = real(b, 108); p.line_space = real(b, 112);
                require(p.font < fonts.size(), "textbox font index outside list");
            } else if (p.kind == 0x776e6431) {
                b.check(0, 104);
                for (std::size_t i = 0; i < 4; ++i) p.inflation[i] = real(b, 76 + 4*i);
                const auto frames = b.u8(92);
                require(frames == 0 || frames == 1 || frames == 4 || frames == 8, "invalid window frame count");
                const auto content = relative(b, 0, 96, 104); b.check(content, 20);
                for (std::size_t i = 0; i < 4; ++i) p.colors[i] = b.be32(content + 4*i);
                p.material = b.be16(content + 16);
                const auto count = b.u8(content + 18);
                require(count <= 8, "invalid window texture-coordinate count");
                b.check(content + 20, std::size_t(count) * 32);
                for (std::size_t i = 0; i < count; ++i) {
                    std::array<float,8> coords{};
                    for (std::size_t j = 0; j < 8; ++j) coords[j] = real(b, content + 20 + 32*i + 4*j);
                    p.coordinates.push_back(coords);
                }
                if (frames) {
                    const auto table = relative(b, 0, 100, 104); b.check(table, std::size_t(frames) * 4);
                    for (std::size_t i = 0; i < frames; ++i) {
                        const auto frame = relative(b, 0, table + 4*i, 104); b.check(frame, 4);
                        const auto material = b.be16(frame); const auto flip = b.u8(frame + 2);
                        require(material < materials.size() && flip < 6, "invalid window frame material/texture flip");
                        p.frames.push_back({material, flip});
                    }
                }
            } else require(b.size() == 76, "pane record length mismatch");
            if (p.kind == 0x70696331 || p.kind == 0x74787431 || p.kind == 0x776e6431)
                require(p.material < materials.size(), "pane material index outside list");
            last = panes.size(); panes.push_back(std::move(p)); break;
        }
        case 0x70617331:
            require(b.size() == 8 && last && !root_group && (parents.empty() || panes[*last].parent == parents.back()),
                    "invalid pane begin marker"); parents.push_back(*last); last.reset(); break;
        case 0x70616531:
            require(b.size() == 8 && !parents.empty() && !root_group, "unbalanced pane end marker");
            last = parents.back(); parents.pop_back(); break;
        case 0x67727031: {
            require(!panes.empty() && parents.empty(), "group outside completed pane tree");
            b.check(0, 28); const auto count = b.be16(24);
            require(b.size() == 28 + std::size_t(count) * 16, "group length mismatch");
            LayoutGroup group; group.name = fixed(b, 8, 16);
            for (unsigned i = 0; i < count; ++i) group.panes.push_back(fixed(b, 28 + i * 16, 16));
            if (root_group && group_depth == 1) groups.push_back(std::move(group));
            root_group = true; break;
        }
        case 0x67727331:
            require(root_group && b.size() == 8 && group_depth < 256, "invalid group begin marker");
            ++group_depth; break;
        case 0x67726531:
            require(root_group && b.size() == 8 && group_depth, "unbalanced group end marker");
            --group_depth; break;
        default: {
            const char kind[]{char(section.kind >> 24), char(section.kind >> 16), char(section.kind >> 8), char(section.kind), 0};
            throw AssetError(std::string("unsupported layout section ") + kind);
        }
        }
    }
    require(layout && !panes.empty() && parents.empty() && root_group && !group_depth, "incomplete layout tree");
    for (const auto& m : materials) for (const auto& texture : m.textures)
        require(texture.index < textures.size(), "material texture index outside list");
}
} // namespace galaxy::assets
