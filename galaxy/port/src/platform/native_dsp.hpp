#pragma once
#include <cstddef>
#include <cstdint>

namespace galaxy::platform {
// Coherent host memory replaces the DSP-only SDK cache operations.
void dsp_memory_fence(const void*, std::size_t);
// The DMA address the audio DSP uses for game memory; 0 for nullptr. Aborts for memory the DSP
// cannot reach: outside the game arenas and the JAudio tables.
std::uint32_t dsp_address(const void*);
inline std::uint32_t dsp_address(std::uintptr_t pointer) { return dsp_address(reinterpret_cast<const void*>(pointer)); }
// Call only after the audio worker and callbacks have stopped.
void shutdown_native_dsp() noexcept;
#ifdef GALAXY_TEST_STAGE
bool native_dsp_idle();
#endif
}
