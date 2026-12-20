#pragma once
#include "assets/byte_view.hpp"
class JKRHeap;
struct ResTIMG;
namespace galaxy::compat {
// Owns a native header and canonical pixels until the owning game heap is cleared.
const ResTIMG* load_native_bti(assets::ByteView, JKRHeap*);
const ResTIMG* load_native_bti(const void* bounded_resource);
}
