#pragma once
#include <cstddef>
#include <cstdint>
class JKRHeap;

namespace galaxy::platform {
// Raw or Yaz0 member bytes -> one owned game-heap allocation; no archive ownership transfer.
void* decompress_archive_member(const void* source, std::size_t size, JKRHeap* heap, int alignment);
void* decompress_archive_member(const void* source, std::size_t size, JKRHeap* heap, int alignment,
                                std::uint32_t* output_size);
} // namespace galaxy::platform
