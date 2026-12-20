#pragma once

#include <cstddef>
#include <cstdint>

class JKRMemArchive;
class JKRArchive;
class JKRHeap;
namespace galaxy::assets { class ByteView; }

namespace galaxy::compat {
// Pinned RMGE01 maximum observed archive is 3,089,920 bytes; this is not a mod limit promise.
constexpr std::size_t native_archive_byte_limit = 32u * 1024u * 1024u;
struct ArchiveMemoryStats {
    std::size_t source_bytes;
    std::size_t owned_source_bytes;
    std::size_t metadata_bytes;
    std::size_t cached_bytes;
};
// Only exact live native archive resources or validated JKR allocation bases.
std::uint32_t resolve_native_resource_size(const void* data);
// Uncompressed member of a mounted MEM archive; the view borrows the archive source.
assets::ByteView original_archive_resource(const JKRArchive& archive, std::uint16_t id);
// Copies every member into the archive's heap so later lookups allocate nothing. Not
// transactional on allocation failure; call before the parent heap is trimmed.
void materialize_archive_resources(JKRArchive& archive);
void materialize_heap_archive_resources(JKRHeap* heap);
ArchiveMemoryStats archive_memory_stats(const JKRMemArchive& archive);
} // namespace galaxy::compat
