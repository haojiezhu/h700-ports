#include "game/native_star_pointer.hpp"
#include <Game/Screen/StarPointerDirector.hpp>
#include <Game/Util/ScreenUtil.hpp>
#include <revolution/mtx.h>
#include <cmath>

namespace galaxy::compat {
bool move_pointer_to_screen_edge(TVec2f& output, const TVec2f& position,
    const TVec2f& direction, f32 width, f32 height, f32 margin_x, f32 margin_y) {
    const auto inside = [&](const TVec2f& p) {
        return p.x >= margin_x && p.x <= width - margin_x &&
               p.y >= margin_y && p.y <= height - margin_y;
    };
    if (!inside(position) || !std::isfinite(direction.x) || !std::isfinite(direction.y) ||
        (direction.x == 0 && direction.y == 0)) return false;
    Vec ray{direction.x, direction.y, 0};
    PSVECNormalize(&ray, &ray);
    if (ray.x != 0) {
        const auto boundary = ray.x > 0 ? width - margin_x : margin_x;
        const auto distance = (boundary - position.x) / ray.x;
        const TVec2f candidate(position.x + ray.x * distance, position.y + ray.y * distance);
        if (inside(candidate)) { output = candidate; return true; }
    }
    if (ray.y != 0) {
        const auto boundary = ray.y > 0 ? height - margin_y : margin_y;
        const auto distance = (boundary - position.y) / ray.y;
        const TVec2f candidate(position.x + ray.x * distance, position.y + ray.y * distance);
        if (inside(candidate)) { output = candidate; return true; }
    }
    return false;
}
}
namespace StarPointerFunction {
bool forceOutsideScreenEdge(TVec2f* output, const TVec2f& position,
    const TVec2f& direction, f32 margin_x, f32 margin_y) {
    return output && galaxy::compat::move_pointer_to_screen_edge(*output, position,
        direction, MR::getScreenWidth(), MR::getScreenHeight(), margin_x, margin_y);
}
}
