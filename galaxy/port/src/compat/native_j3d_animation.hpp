#pragma once
#include "assets/byte_view.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <memory>
#include <vector>
struct J3DAnmVtxColor;
namespace galaxy::compat {
struct NativeAnimationResource : JKRDisposer {
    std::vector<std::uint64_t> words;
    std::size_t size;
    void* data(){return words.data();}
};
std::shared_ptr<NativeAnimationResource> native_animation_resource(assets::ByteView);
void native_animation_indices(J3DAnmVtxColor&,const void* block,std::uint32_t bytes,const std::uint32_t records[2],const std::uint32_t indices[2]);
}
