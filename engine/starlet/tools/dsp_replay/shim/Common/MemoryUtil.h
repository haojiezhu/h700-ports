#pragma once
#include <cstddef>
#include <cstdlib>
namespace Common {
inline void* AllocateMemoryPages(std::size_t size) { return std::calloc(1, size); }
inline void FreeMemoryPages(void* ptr, std::size_t) { std::free(ptr); }
inline void WriteProtectMemory(void*, std::size_t, bool = false) {}
inline void UnWriteProtectMemory(void*, std::size_t, bool = false) {}
}
