#pragma once

#include "graphics/native_gx_sdk.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <utility>

// The SDK's GXTypes.h defines gx as a macro for its state block.
#pragma push_macro("gx")
#undef gx
namespace galaxy::compat {
// Registers vertex data the game fills on the host with GX until the current game
// heap disposes the registration, so the heap that owns the array bounds it. Data
// shared by several owners, such as a static table, stays registered while any holds it.
inline void retain_vertex_source(const void* data, std::size_t bytes, galaxy::gx::SourceEncoding encoding) {
    struct Retained : JKRDisposer {
        std::shared_ptr<const galaxy::gx::NativeSource> source;
    };
    auto source = galaxy::gx::share_bound_source(data, bytes, encoding);
    if (!source || !*source) throw std::runtime_error("cannot register native vertex data");
    auto* retained = new Retained;
    if (!retained) throw std::bad_alloc();
    retained->source = std::move(source);
}
inline void retain_vertex_floats(const void* data, std::size_t bytes) {
    retain_vertex_source(data, bytes, galaxy::gx::SourceEncoding::native_f32);
}
inline void retain_vertex_shorts(const void* data, std::size_t bytes) {
    retain_vertex_source(data, bytes, galaxy::gx::SourceEncoding::native_u16);
}
}  // namespace galaxy::compat
#pragma pop_macro("gx")
