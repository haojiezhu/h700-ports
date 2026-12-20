#include "assets/u8.hpp"
#include <algorithm>
#include <array>

namespace galaxy::assets {
namespace {
constexpr std::uint32_t max_entries = 65536, max_depth = 64;
constexpr std::size_t max_path = 4096;
unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }
bool same(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](unsigned char x, unsigned char y) { return lower(x) == lower(y); });
}
U8Layout header(ByteView source) {
    if (source.size() > u8_archive_byte_limit) throw AssetError("U8 source exceeds byte limit");
    source.check(0, 32);
    if (source.be32(0) != 0x55aa382d) throw AssetError("invalid U8 magic");
    const auto fst = source.be32(4);
    source.check(fst, 12);
    return {fst, source.be32(8), source.be32(12), source.be32(fst + 8)};
}
}
U8View::U8View(ByteView source, U8Layout layout) : source_(source), layout_(layout) {
    if (source.size() > u8_archive_byte_limit || layout.fst_offset < 32 || !layout.entry_count || layout.entry_count > max_entries)
        throw AssetError("invalid U8 layout bounds");
    source.check(layout.fst_offset, layout.fst_size);
    const auto strings = checked_add(layout.fst_offset, checked_multiply(layout.entry_count, 12));
    const auto metadata_end = checked_add(layout.fst_offset, layout.fst_size);
    if (strings >= metadata_end || metadata_end > layout.data_offset || layout.data_offset > source.size())
        throw AssetError("U8 tables overlap payload or exceed source");
    strings_ = source.subview(strings, metadata_end - strings);
}
U8View U8View::from_validated(ByteView source, U8Layout layout) { return U8View(source, layout); }
U8View::U8View(ByteView source) : U8View(source, header(source)) {
    const auto root = entry(0);
    if (!root.directory || root.parent_or_offset != 0 || root.next_or_length != layout_.entry_count)
        throw AssetError("invalid U8 root");
    (void)name(0);
    std::array<std::uint32_t, max_depth> parents{};
    unsigned depth = 1;
    for (std::uint32_t i = 1; i < layout_.entry_count; ++i) {
        while (depth && entry(parents[depth - 1]).next_or_length == i) --depth;
        if (!depth) throw AssetError("invalid U8 directory nesting");
        const auto record = entry(i);
        const auto filename = name(i);
        if (filename.empty() || filename.find('/') != std::string_view::npos)
            throw AssetError("invalid U8 filename");
        if (record.directory) {
            if (record.parent_or_offset != parents[depth - 1] || record.next_or_length <= i ||
                record.next_or_length > entry(parents[depth - 1]).next_or_length || depth == max_depth)
                throw AssetError("invalid U8 directory extent or parent");
            parents[depth++] = i;
        } else {
            (void)file(i);
        }
    }
}
U8Entry U8View::entry(std::uint32_t index) const {
    if (index >= layout_.entry_count) throw AssetError("U8 index outside table");
    const auto at = std::size_t(layout_.fst_offset) + std::size_t(index) * 12;
    const auto word = source_.be32(at);
    if ((word >> 24) > 1) throw AssetError("invalid U8 entry type");
    return {word & 0xffffff, source_.be32(at + 4), source_.be32(at + 8), bool(word >> 24)};
}
std::string_view U8View::name(std::uint32_t index) const {
    const auto offset = entry(index).name_offset;
    strings_.check(offset, 1);
    return strings_.cstring(offset, std::min<std::size_t>(256, strings_.size() - offset));
}
ByteView U8View::file(std::uint32_t index) const {
    const auto record = entry(index);
    if (record.directory || record.parent_or_offset < layout_.data_offset)
        throw AssetError("U8 file points into metadata or is directory");
    return source_.subview(record.parent_or_offset, record.next_or_length);
}
std::optional<std::uint32_t> U8View::resolve(std::string_view path, std::uint32_t cwd) const {
    if (!entry(cwd).directory || path.size() > max_path || path.find('\0') != std::string_view::npos)
        throw AssetError("invalid U8 lookup path or current directory");
    while (!path.empty()) {
        if (path.front() == '/') { cwd = 0; path.remove_prefix(1); continue; }
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        if (part == "..") cwd = entry(cwd).parent_or_offset;
        else if (part != ".") {
            std::optional<std::uint32_t> found;
            const auto end = entry(cwd).next_or_length;
            for (auto i = cwd + 1; i < end;) {
                const auto child = entry(i);
                const auto filename = name(i);
                if (filename != "." && (slash == std::string_view::npos || child.directory) && same(part, filename)) { found = i; break; }
                const auto next = filename == "." ? i + 1 : child.directory ? child.next_or_length : i + 1;
                if (next <= i || next > end) throw AssetError("invalid U8 sibling progression");
                i = next;
            }
            if (!found) return {};
            cwd = *found;
        }
        if (slash == std::string_view::npos) return cwd;
        path.remove_prefix(slash + 1);
    }
    return cwd;
}
std::string U8View::directory_path(std::uint32_t index) const {
    if (!entry(index).directory) throw AssetError("U8 current path is not a directory");
    std::string path = "/";
    unsigned depth = 0;
    while (index) {
        if (++depth > max_depth) throw AssetError("U8 parent chain exceeds depth limit");
        path = "/" + std::string(name(index)) + path;
        if (path.size() > max_path) throw AssetError("U8 path exceeds limit");
        const auto parent = entry(index).parent_or_offset;
        if (parent >= index) throw AssetError("invalid U8 parent chain");
        index = parent;
    }
    return path;
}
} // namespace galaxy::assets
