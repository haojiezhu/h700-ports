#pragma once

#include "assets/byte_view.hpp"
#include <optional>
#include <string>

namespace galaxy::assets {
constexpr std::size_t u8_archive_byte_limit = 32u * 1024u * 1024u;
struct U8Layout {
    std::uint32_t fst_offset;
    std::uint32_t fst_size;
    std::uint32_t data_offset;
    std::uint32_t entry_count;
};
struct U8Entry {
    std::uint32_t name_offset;
    std::uint32_t parent_or_offset;
    std::uint32_t next_or_length;
    bool directory;
};
// Borrows the entire immutable source. Records are decoded by byte reads.
class U8View {
public:
    explicit U8View(ByteView source);
    // Reuse a layout returned by validation of the same still-immutable span.
    static U8View from_validated(ByteView source, U8Layout layout);
    U8Layout layout() const noexcept { return layout_; }
    U8Entry entry(std::uint32_t index) const;
    std::string_view name(std::uint32_t index) const;
    ByteView file(std::uint32_t index) const;
    std::optional<std::uint32_t> resolve(std::string_view path, std::uint32_t cwd = 0) const;
    std::string directory_path(std::uint32_t index) const;
private:
    U8View(ByteView source, U8Layout layout);
    ByteView source_;
    U8Layout layout_{};
    ByteView strings_;
};
} // namespace galaxy::assets
