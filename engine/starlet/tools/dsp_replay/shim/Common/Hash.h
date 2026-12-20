#pragma once
#include <cstddef>
#include "Common/CommonTypes.h"
namespace Common {
inline u32 HashAdler32(const u8* data, std::size_t len) {
  u32 a = 1, b = 0;
  for (std::size_t i = 0; i < len; ++i) { a = (a + data[i]) % 65521; b = (b + a) % 65521; }
  return (b << 16) | a;
}
}
