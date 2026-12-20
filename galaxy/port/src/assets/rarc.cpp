#include "assets/rarc.hpp"

#include <limits>
#include <utility>

namespace galaxy::assets {
namespace {

// Matches CArcName: ASCII case-folded query; bytes >= 128 are compared unchanged and hashed as signed chars.
bool same_name(std::string_view query, std::string_view stored, std::uint16_t stored_hash) {
    if (query.size() != stored.size()) return false;
    std::uint16_t hash = 0;
    for (std::size_t i = 0; i < query.size(); ++i) {
        const auto c = static_cast<unsigned char>(query[i]);
        const auto lower = c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
        if (lower != static_cast<unsigned char>(stored[i])) return false;
        const auto signed_byte = lower < 128 ? std::int32_t(lower) : std::int32_t(lower) - 256;
        hash = static_cast<std::uint16_t>(hash * 3u + static_cast<std::uint32_t>(signed_byte));
    }
    return hash == stored_hash;
}

} // namespace

RarcView::RarcView(ByteView source) : source_(std::move(source)) {
    source_.check(0, 32);
    if (source_.be32(0) != 0x52415243) throw AssetError("invalid RARC magic");
    const std::size_t archive_size = source_.be32(4);
    if (archive_size < 64) throw AssetError("invalid RARC size");
    source_ = source_.subview(0, archive_size);
    const std::size_t info = source_.be32(8);
    if (info < 32) throw AssetError("invalid RARC info offset");
    source_.check(info, 32);
    data_offset_ = checked_add(info, source_.be32(12));
    const std::size_t data_size = source_.be32(16);
    source_.check(data_offset_, data_size);
    if (data_offset_ < checked_add(info, 32)) throw AssetError("RARC data overlaps header");
    const auto metadata = [&](std::size_t relative, std::size_t length) {
        if (relative < 32) throw AssetError("RARC table overlaps header");
        const auto offset = checked_add(info, relative);
        if (offset > data_offset_ || length > data_offset_ - offset)
            throw AssetError("RARC table outside metadata");
        source_.check(offset, length);
        return offset;
    };
    const std::size_t directory_count = source_.be32(info);
    if (directory_count == 0) throw AssetError("RARC has no root directory");
    const auto directory_offset = metadata(source_.be32(info + 4), checked_multiply(directory_count, 16));
    const std::size_t entry_count = source_.be32(info + 8);
    const auto entry_offset = metadata(source_.be32(info + 12), checked_multiply(entry_count, 20));
    const std::size_t string_size = source_.be32(info + 16);
    strings_ = source_.subview(metadata(source_.be32(info + 20), string_size), string_size);
    const auto name_at = [&](std::size_t offset) {
        strings_.check(offset, 0);
        return strings_.cstring(offset, strings_.size() - offset);
    };
    directories_.reserve(directory_count);
    for (std::size_t i = 0; i < directory_count; ++i) {
        const auto at = directory_offset + i * 16;
        RarcDirectory directory{source_.be32(at), source_.be32(at + 4),
                                source_.be32(at + 12), source_.be16(at + 10)};
        (void)name_at(directory.name_offset);
        if (directory.first_entry > entry_count || directory.entry_count > entry_count - directory.first_entry)
            throw AssetError("RARC directory entries outside table");
        directories_.push_back(std::move(directory));
    }
    entries_.reserve(entry_count);
    for (std::size_t i = 0; i < entry_count; ++i) {
        const auto at = entry_offset + i * 20;
        const auto attributes = source_.be32(at + 4);
        RarcEntry entry{source_.be16(at), source_.be16(at + 2), static_cast<std::uint8_t>(attributes >> 24),
                        attributes & 0xffffffu, source_.be32(at + 8), source_.be32(at + 12)};
        const auto name = name_at(entry.name_offset);
        if ((entry.flags & 3u) != 1u && (entry.flags & 3u) != 2u)
            throw AssetError("invalid RARC entry type");
        if (entry.is_directory()) {
            if (entry.offset_or_directory >= directory_count &&
                !(name == ".." && entry.offset_or_directory == std::numeric_limits<std::uint32_t>::max()))
                throw AssetError("RARC directory index outside table");
        } else if (entry.offset_or_directory > data_size || entry.size > data_size - entry.offset_or_directory) {
            throw AssetError("RARC file outside data section");
        }
        entries_.push_back(std::move(entry));
    }
}

std::string_view RarcView::directory_name(std::size_t index) const {
    if (index >= directories_.size()) throw AssetError("RARC directory index outside table");
    const auto offset = directories_[index].name_offset;
    return strings_.cstring(offset, strings_.size() - offset);
}

std::string_view RarcView::entry_name(std::size_t index) const {
    if (index >= entries_.size()) throw AssetError("RARC entry index outside table");
    const auto offset = entries_[index].name_offset;
    return strings_.cstring(offset, strings_.size() - offset);
}

std::optional<std::size_t> RarcView::find(std::string_view path) const {
    std::size_t directory_index = 0;
    if (!path.empty() && path.front() == '/') path.remove_prefix(1);
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto component = path.substr(0, slash);
        if (component.empty()) return std::nullopt;
        const bool last = slash == std::string_view::npos;
        const auto& directory = directories_[directory_index];
        std::optional<std::size_t> match;
        for (std::size_t i = directory.first_entry; i < directory.first_entry + directory.entry_count; ++i) {
            if (same_name(component, entry_name(i), entries_[i].hash)) { match = i; break; }
        }
        if (!match) return std::nullopt;
        const auto& entry = entries_[*match];
        if (last) return match;
        if (!entry.is_directory() || entry.offset_or_directory >= directories_.size()) return std::nullopt;
        directory_index = entry.offset_or_directory;
        path.remove_prefix(slash + 1);
    }
    return std::nullopt;
}

ByteView RarcView::file(std::size_t entry_index) const {
    if (entry_index >= entries_.size()) throw AssetError("RARC entry index outside table");
    const auto& entry = entries_[entry_index];
    if (entry.is_directory()) throw AssetError("RARC entry is a directory");
    return source_.subview(checked_add(data_offset_, entry.offset_or_directory), entry.size);
}

RarcArchive::RarcArchive(Bytes source) : RarcView(ByteView(source)), storage_(std::move(source)) {}
Bytes RarcArchive::file(std::size_t index) const {
    const auto view = RarcView::file(index);
    return storage_.subview(static_cast<std::size_t>(view.data() - storage_.data()), view.size());
}

} // namespace galaxy::assets
