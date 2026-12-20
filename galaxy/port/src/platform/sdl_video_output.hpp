#pragma once
#include "platform/native_video.hpp"
namespace starlet::gx {
class GlesRenderer;
}
struct SDL_Window;
namespace galaxy::platform {
class SdlVideoOutput final : public VideoBackend {
  public:
    SdlVideoOutput(SDL_Window *, starlet::gx::GlesRenderer &);
    // Retraces require the game thread's live NativeGx binding and current GL context.
    void retrace(const VideoOutput &) override;

  private:
    SDL_Window *window_;
    starlet::gx::GlesRenderer &renderer_;
};
} // namespace galaxy::platform
