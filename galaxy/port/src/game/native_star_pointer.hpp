#pragma once
#include <JSystem/JGeometry/TVec.hpp>
namespace galaxy::compat {
bool move_pointer_to_screen_edge(TVec2f& output, const TVec2f& position,
    const TVec2f& direction, f32 width, f32 height, f32 margin_x, f32 margin_y);
}
