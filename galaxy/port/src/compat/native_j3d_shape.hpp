#pragma once
#include "assets/byte_view.hpp"
#include <JSystem/JKernel/JKRDisposer.hpp>
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <memory>
#include <vector>

class J3DShape;

namespace galaxy::compat {
void load_j3d_array_base(unsigned attribute, const void*);
void load_j3d_vtx_arrays(const void* pos, const void* nrm, const void* col, bool hasNBT);
struct ShapeCommands : JKRDisposer {
    std::vector<std::uint8_t> bytes;
    gx::NativeSource source;
};
// Plain host-heap instanced DL cache (no JKRDisposer, safe to allocate lazily on helper thread).
struct InstancedShapeDL {
    std::vector<std::uint8_t> bytes;
    gx::NativeSource source;
};
struct InstancedShapeCache;
std::shared_ptr<InstancedShapeCache> prepare_instanced_shape_cache(assets::ByteView, std::uint32_t stride);
std::uint32_t instanced_shape_max_batch(const InstancedShapeCache*) noexcept;
const InstancedShapeDL* get_instanced_shape_dl(InstancedShapeCache*, std::uint32_t count);
void coalesce_j3d_shape(J3DShape&);
std::shared_ptr<ShapeCommands> coalesce_shape_commands(assets::ByteView, std::uint32_t stride);
std::uint32_t shape_vertex_count(assets::ByteView, std::uint32_t stride);
std::shared_ptr<ShapeCommands> add_shape_texture_matrix(assets::ByteView, std::uint32_t stride,
                                                        std::uint32_t offset, std::uint32_t base);
} // namespace galaxy::compat
