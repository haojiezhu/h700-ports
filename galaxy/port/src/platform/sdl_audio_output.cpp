#include "platform/sdl_audio_output.hpp"
#include "compat/native_heap.hpp"
#include <cstdio>
#include <stdexcept>

namespace galaxy::platform {
SdlAudioOutput::~SdlAudioOutput() { close(); }
void SdlAudioOutput::close() noexcept {
    galaxy::compat::HostAllocationScope host;
    output_.close();
}
void SdlAudioOutput::configure(unsigned rate, AudioPull pull, void* context) {
    if ((rate != 32028 && rate != 48043) || !pull || !context) throw std::invalid_argument("invalid native SDL audio format");
    galaxy::compat::HostAllocationScope host;
    output_.open_pull(rate, pull, context);
    // Without a device a silent clock keeps the game's DMA running; the log says why.
    if (!output_.stats().device) std::printf("Audio: no device (%s)\n", output_.device_error().c_str());
}
}
