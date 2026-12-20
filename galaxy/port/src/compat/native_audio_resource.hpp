#pragma once
#include "assets/byte_view.hpp"
namespace galaxy::compat {
class AudioResourceScope {
  public:
    explicit AudioResourceScope(assets::ByteView);
    ~AudioResourceScope();
    AudioResourceScope(const AudioResourceScope &) = delete;
    AudioResourceScope &operator=(const AudioResourceScope &) = delete;

  private:
    friend assets::ByteView audio_resource_view(const void *);
    assets::ByteView bytes_;
    const AudioResourceScope *previous_;
};
// A pointer must belong to a live BAA dispatch span or an exact native resource.
assets::ByteView audio_resource_view(const void *);
} // namespace galaxy::compat
