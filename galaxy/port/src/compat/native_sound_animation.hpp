#pragma once
#include "assets/byte_view.hpp"
class JKRHeap;
class JAUSoundAnimation;
namespace galaxy::compat {
const JAUSoundAnimation* load_native_sound_animation(assets::ByteView, JKRHeap*);
}
