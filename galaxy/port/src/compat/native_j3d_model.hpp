#pragma once
#include "assets/byte_view.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <memory>
#include <vector>

namespace galaxy::compat {
struct ModelSourceRegion {
    std::size_t offset, bytes;
    gx::SourceEncoding encoding;
};
struct NativeModelResource : JKRDisposer {
    std::vector<std::uint64_t> words;
    std::size_t bytes = 0;
    std::vector<ModelSourceRegion> regions;
    std::vector<gx::NativeSource> sources;
    void *data() { return words.data(); }
};
std::shared_ptr<NativeModelResource> native_model_resource(assets::ByteView);
void bind_native_model_sources(NativeModelResource &);
} // namespace galaxy::compat
