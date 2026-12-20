#pragma once

#include "platform/native_video.hpp"
#include <memory>

namespace galaxy::application {
// Single owner, on the VI thread. Game consumers must be quiescent before
// destruction; the borrowed video backend must outlive this object.
class NativeBoot {
public:
    NativeBoot(const char* extracted_disc, const char* embedded, platform::VideoBackend&, const char* save_directory = nullptr);
    ~NativeBoot();
    NativeBoot(const NativeBoot&) = delete;
    NativeBoot& operator=(const NativeBoot&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
