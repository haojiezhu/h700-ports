#pragma once

#include "starlet/gx/decoder.hpp"

namespace starlet::gx {

// Later runs start after three-byte primitive headers. A whole run can be disabled.
inline const std::uint8_t* last_normal_cursor(const Draw& draw) {
    const auto& l = draw.layout;
    if (!l.stride || !draw.vertices.data) return nullptr;
    std::size_t matrices = 0;
    for (bool present : l.matrix_indices) matrices += present;
    const PrimitiveRun single{draw.primitive, draw.vertex_count, 0};
    for (unsigned r = draw.merged() ? draw.run_count : 1; r; --r) {
        const auto& run = draw.merged() ? draw.runs[r - 1] : single;
        if (run.offset > draw.vertices.size || run.vertex_count > (draw.vertices.size - run.offset) / l.stride)
            return nullptr;
        for (std::size_t i = run.vertex_count; i-- > 0;) {
            const auto* p = draw.vertices.data + run.offset + i * l.stride + matrices;
            if (l.position.mode == AttributeMode::index8 && p[0] == 255) continue;
            if (l.position.mode == AttributeMode::index16 && p[0] == 255 && p[1] == 255) continue;
            return p + l.position.fifo_bytes;
        }
    }
    return nullptr;
}

} // namespace starlet::gx
