#pragma once
#include "assets/byte_view.hpp"
class JKRHeap;
struct KCLFile;
namespace galaxy::compat {
// Native collision geometry follows the selected resource heap's lifetime.
KCLFile *load_native_collision(assets::ByteView, JKRHeap *);
}
