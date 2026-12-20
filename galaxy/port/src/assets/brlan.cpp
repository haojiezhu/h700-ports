#include "assets/brlan.hpp"
#include "assets/layout_reader.hpp"
#include <limits>

namespace galaxy::assets {
using namespace layout_reader;
Brlan::Brlan(ByteView bytes) : source(bytes) {
    bool tag = false, animation = false;
    for (auto section : blocks(bytes, 0x524c414e)) {
        auto b = section.bytes;
        if (section.kind == 0x70617431) {
            require(!tag && !animation, "duplicate/late animation tag"); tag = true; b.check(0, 28);
            require(b.be16(10) == 0, "animation group tags are not implemented");
            auto name_at = relative(b, 0, 12, 28); (void)name(b, name_at);
            require(b.be32(16) >= 28 && b.be32(16) <= b.size(), "invalid animation tag group offset");
            require((b.u8(24) & ~1u) == 0, "unsupported animation tag flags");
            continue;
        }
        require(section.kind == 0x70616931 && !animation, "unsupported/duplicate animation section");
        animation = true; animation_offset = section.offset; b.check(0, 20);
        frames = b.be16(8); require(frames != 0 && b.u8(10) <= 1, "invalid animation duration/loop"); loop = b.u8(10) != 0;
        const auto file_count = b.be16(12); b.check(20, std::size_t(file_count)*4);
        for (unsigned i = 0; i < file_count; ++i)
            files.push_back(name(b, relative(b, 20, 20+i*4, std::size_t(file_count)*4)));
        auto count = b.be16(14); auto table = b.be32(16);
        require(table >= 20+std::size_t(file_count)*4 && table <= b.size(), "animation content table overlaps header"); b.check(table, std::size_t(count) * 4);
        contents.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto at = relative(b, 0, table + 4*i, table + std::size_t(count)*4); b.check(at, 24);
            LayoutAnimationContent c; c.name = fixed(b, at, 20);
            require(b.u8(at + 21) <= 1, "unknown animation content type"); c.material = b.u8(at + 21) != 0;
            auto infos = b.u8(at + 20); b.check(at + 24, std::size_t(infos)*4); c.infos.reserve(infos);
            for (std::size_t j = 0; j < infos; ++j) {
                auto info = relative(b, at, at + 24 + 4*j, 24 + std::size_t(infos)*4); b.check(info, 8);
                LayoutAnimationInfo v; v.kind = b.be32(info);
                bool step = v.kind == 0x524c5649 || v.kind == 0x524c5450;
                bool admitted = c.material ? v.kind == 0x524c4d43 || v.kind == 0x524c5453 || v.kind == 0x524c5450 :
                    v.kind == 0x524c5041 || v.kind == 0x524c5649 || v.kind == 0x524c5643;
                require(admitted, "unsupported animation kind/content");
                auto targets = b.u8(info + 4); b.check(info + 8, std::size_t(targets)*4); v.targets.reserve(targets);
                for (std::size_t k = 0; k < targets; ++k) {
                    auto target = relative(b, info, info + 8 + 4*k, 8 + std::size_t(targets)*4); b.check(target, 12);
                    LayoutAnimationTarget t; t.id = b.u8(target); t.target = b.u8(target + 1);
                    require(b.u8(target + 2) == (step ? 1 : 2), "animation curve type disagrees with kind");
                    auto limit = v.kind == 0x524c5041 ? 10 : v.kind == 0x524c5649 ? 1 : v.kind == 0x524c5643 ? 17 :
                        v.kind == 0x524c4d43 ? 32 : v.kind == 0x524c5450 ? 1 : 5;
                    require(t.target < limit, "animation target outside object fields");
                    auto keys = b.be16(target + 4); require(keys != 0, "empty animation curve");
                    auto values = relative(b, target, target + 8, 12); b.check(values, std::size_t(keys)*(step ? 8 : 12));
                    float previous = -std::numeric_limits<float>::infinity();
                    for (std::size_t key = 0; key < keys; ++key) {
                        auto pos = values + key*(step ? 8 : 12); auto frame = real(b, pos);
                        require(frame >= previous, "unordered animation keys"); previous = frame;
                        if (step) {
                            const auto value = b.be16(pos+4);
                            if (v.kind == 0x524c5450 && !files.empty()) require(value < files.size(), "animation texture file index outside list");
                            t.steps.push_back({frame, value});
                        }
                        else t.hermite.push_back({frame, real(b, pos + 4), real(b, pos + 8)});
                    }
                    v.targets.push_back(std::move(t));
                }
                c.infos.push_back(std::move(v));
            }
            contents.push_back(std::move(c));
        }
    }
    require(animation, "missing animation data");
}
} // namespace galaxy::assets
