#include "assets/kcl.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

namespace galaxy::assets {
namespace {
void require(bool value, const char *reason) {
    if (!value)
        throw AssetError(reason);
}
std::int32_t signed_word(std::uint32_t n) {
    std::int32_t result;
    std::memcpy(&result, &n, 4);
    return result;
}
}
Kcl::Kcl(ByteView data) : source_(data) {
    data.check(0, 56);
    require(data.size() <= 32u * 1024u * 1024u, "KCL exceeds native input bound");
    for (unsigned i = 0; i < 4; ++i)
        offsets[i] = data.be32(i * 4);
    // Prism 0 is unused; its record can overlap the end of the normals section.
    const auto first_prism = checked_add(offsets[2], 16);
    require(offsets[0] >= 56 && offsets[0] <= offsets[1] && offsets[1] <= first_prism &&
                first_prism <= offsets[3] && offsets[3] < data.size(),
            "invalid KCL section order");
    for (auto offset : offsets)
        require(offset % 4 == 0, "unaligned KCL section");
    require((offsets[1] - offsets[0]) % 12 == 0 && (first_prism - offsets[1]) % 12 == 0 &&
                (offsets[3] - first_prism) % 16 == 0,
            "invalid KCL record extents");
    positions = (offsets[1] - offsets[0]) / 12;
    normals = (first_prism - offsets[1]) / 12;
    triangles = (offsets[3] - first_prism) / 16;
    require(positions <= 65536 && normals <= 65536 && triangles <= 65535, "KCL index domain exceeded");
    thickness = data.be_float(16);
    require(std::isfinite(thickness) && thickness >= 0, "invalid KCL thickness");
    for (unsigned i = 0; i < 3; ++i) {
        minimum[i] = data.be_float(20 + i * 4);
        masks[i] = data.be32(32 + i * 4);
        shifts[i] = signed_word(data.be32(44 + i * 4));
        require(std::isfinite(minimum[i]), "invalid KCL minimum");
        const auto low = ~masks[i];
        require((low & (low + 1)) == 0, "invalid KCL dimension mask");
    }
    require(shifts[0] >= 0 && shifts[0] <= 31, "invalid KCL block width");
    for (auto at = offsets[0]; at < first_prism; at += 4)
        require(std::isfinite(data.be_float(at)), "non-finite KCL vector");
    for (auto at = first_prism; at < offsets[3]; at += 16) {
        require(std::isfinite(data.be_float(at)), "non-finite KCL prism height");
        require(data.be16(at + 4) < positions, "KCL prism position outside table");
        for (unsigned i = 0; i < 4; ++i)
            require(data.be16(at + 6 + i * 2) < normals, "KCL prism normal outside table");
    }
    std::size_t roots = 1;
    if (shifts[1] == -1 && shifts[2] == -1) {
        roots = 1;
    } else {
        std::array<unsigned, 3> bits{};
        for (unsigned i = 0; i < 3; ++i) {
            const auto cells = (std::uint64_t(~masks[i]) >> shifts[0]) + 1;
            require((cells & (cells - 1)) == 0, "invalid KCL root dimension");
            for (auto n = cells; n > 1; n >>= 1)
                ++bits[i];
        }
        require(shifts[1] == int(bits[0]) && shifts[2] == int(bits[0] + bits[1]), "invalid KCL root strides");
        const auto total = bits[0] + bits[1] + bits[2];
        require(total < 32, "KCL root table too large");
        roots = std::size_t(1) << total;
    }
    require(roots <= (data.size() - offsets[3]) / 4, "truncated KCL root table");
    std::map<std::size_t, int> checked_tables;
    std::vector<unsigned char> checked_nodes((data.size() - offsets[3] + 3) / 4);
    std::vector<unsigned char> checked_lists((data.size() - offsets[3] + 1) / 2);
    auto list = [&](std::size_t at) {
        require(at % 2 == 0, "unaligned KCL leaf");
        data.check(at, 4);
        at += 2;
        for (;;) {
            data.check(at, 2);
            auto &checked = checked_lists[(at - offsets[3]) / 2];
            if (checked)
                return;
            const auto prism = data.be16(at);
            require(prism <= triangles, "KCL leaf prism outside table");
            checked = 1;
            if (!prism)
                return;
            at += 2;
        }
    };
    std::function<void(std::size_t, std::size_t, int)> entry;
    std::function<void(std::size_t, int)> table;
    entry = [&](std::size_t base, std::size_t at, int depth) {
        data.check(at, 4);
        auto &seen = checked_nodes[(at - offsets[3]) / 4];
        if (!seen) {
            nodes_.push_back(at);
            seen = 1;
        }
        const auto value = data.be32(at);
        const auto next = checked_add(base, value & 0x7fffffffu);
        if (value & 0x80000000u) {
            list(next);
            return;
        }
        require(depth > 0 && value && next % 4 == 0, "invalid KCL subdivision");
        table(next, depth - 1);
    };
    table = [&](std::size_t base, int depth) {
        data.check(base, 32);
        const auto prior = checked_tables.find(base);
        if (prior != checked_tables.end() && prior->second <= depth)
            return;
        checked_tables[base] = depth;
        for (unsigned i = 0; i < 8; ++i)
            entry(base, base + i * 4, depth);
    };
    for (std::size_t i = 0; i < roots; ++i)
        entry(offsets[3], offsets[3] + i * 4, shifts[0]);
}
std::vector<std::uint32_t> Kcl::native_words() const {
    const auto mirror = (source_.size() + 3) & ~std::size_t(3);
    const auto bytes = checked_add(mirror, source_.size() - offsets[3]);
    std::vector<std::uint32_t> output((bytes + 3) / 4);
    auto *data = reinterpret_cast<unsigned char *>(output.data());
    std::memcpy(data, source_.data(), source_.size());
    auto word = [&](std::size_t at, std::uint32_t value) { std::memcpy(data + at, &value, 4); };
    auto half = [&](std::size_t at, std::uint16_t value) { std::memcpy(data + at, &value, 2); };
    for (std::size_t at = 0; at < 56; at += 4)
        word(at, source_.be32(at));
    for (auto at = offsets[0]; at < offsets[2] + 16; at += 4)
        word(at, source_.be32(at));
    for (auto at = offsets[2] + 16; at < offsets[3]; at += 16) {
        word(at, source_.be32(at));
        for (unsigned i = 4; i < 16; i += 2)
            half(at + i, source_.be16(at + i));
    }
    // Wii leaf lists can overlap node words; native u16 and u32 views must be separate.
    for (auto at = offsets[3]; at + 1 < source_.size(); at += 2)
        half(mirror + at - offsets[3], source_.be16(at));
    for (auto at : nodes_) {
        auto value = source_.be32(at);
        if (value & 0x80000000u) {
            const auto relative = checked_add(value & 0x7fffffffu, mirror - offsets[3]);
            require(relative < 0x80000000u, "native KCL leaf offset exceeded");
            value = 0x80000000u | static_cast<std::uint32_t>(relative);
        }
        word(at, value);
    }
    return output;
}
}
