#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::ar {

// ARAM contents, for a DSP model (the DSP reads samples from ARAM directly).
std::uint8_t* memory();
std::size_t bytes();

// Called after each transfer from main memory into ARAM, on the posting thread, with the
// bytes as ARAM now holds them (DSP recording). nullptr stops it.
using WriteObserver = void (*)(std::uint32_t address, const std::uint8_t* data, std::uint32_t size);
void observe_writes(WriteObserver);

}
