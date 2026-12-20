#pragma once
#include "platform/native_ai.hpp"
#include "starlet/host/audio_output.hpp"
namespace galaxy::platform {
// The AI DMA's output: starlet::host::AudioOutput pulls the game's samples on its own clock
// (src/host/host.md in Starlet). Create and destroy outside native critical sections.
class SdlAudioOutput final : public AudioBackend {
public:
    SdlAudioOutput() = default;
    ~SdlAudioOutput() override;
    void configure(unsigned sample_rate, AudioPull, void*) override;
    void close() noexcept override;
    starlet::host::AudioStats stats() const noexcept { return output_.stats(); }
    std::string device_error() const { return output_.device_error(); }
private:
    starlet::host::AudioOutput output_;
};
}
