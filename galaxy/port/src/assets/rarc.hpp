#pragma once

#include "assets/byte_view.hpp"

#include <optional>

namespace galaxy::assets {

struct RarcDirectory {
    std::uint32_t type;
    std::uint32_t name_offset;
    std::uint32_t first_entry;
    std::uint16_t entry_count;
};

struct RarcEntry {
    std::uint16_t id;
    std::uint16_t hash;
    std::uint8_t flags;
    std::uint32_t name_offset;
    std::uint32_t offset_or_directory;
    std::uint32_t size;
    bool is_directory() const noexcept { return (flags & 2u) != 0; }
    bool is_compressed() const noexcept { return (flags & 4u) != 0; }
};

class RarcView {
public:
    explicit RarcView(ByteView source);
    const std::vector<RarcDirectory>& directories() const noexcept { return directories_; }
    const std::vector<RarcEntry>& entries() const noexcept { return entries_; }
    std::string_view directory_name(std::size_t index) const;
    std::string_view entry_name(std::size_t index) const;
    std::optional<std::size_t> find(std::string_view path) const;
    // Stored bytes; still Yaz0-compressed when is_compressed().
    ByteView file(std::size_t entry_index) const;

private:
    ByteView source_;
    ByteView strings_;
    std::size_t data_offset_ = 0;
    std::vector<RarcDirectory> directories_;
    std::vector<RarcEntry> entries_;
};

// Owning wrapper: file slices retain storage exactly as Bytes does.
class RarcArchive : public RarcView {
public:
    explicit RarcArchive(Bytes source);
    Bytes file(std::size_t entry_index) const;
private:
    Bytes storage_;
};

} // namespace galaxy::assets
