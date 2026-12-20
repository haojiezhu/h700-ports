#pragma once
#include "assets/byte_view.hpp"
#include <array>
#include <memory>
namespace galaxy::platform {
struct ThpPlane {
    std::uint8_t *data;
    std::size_t size;
};
class ThpVideoDecoder {
  public:
    ThpVideoDecoder();
    ~ThpVideoDecoder();
    ThpVideoDecoder(const ThpVideoDecoder &) = delete;
    ThpVideoDecoder &operator=(const ThpVideoDecoder &) = delete;
    void decode(assets::ByteView, unsigned width, unsigned height, std::array<ThpPlane, 3>);
    void reset();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace galaxy::platform
