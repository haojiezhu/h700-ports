#pragma once

namespace galaxy::platform {
// Holding Select fast-forwards the cutscenes the game plays in its engine and skips its movies.
// Logic frames per retrace while a cutscene fast-forwards.
constexpr unsigned cutscene_speed = 4;

// The input layer reports the skip button with each controller sample.
void set_cutscene_skip_held(bool held) noexcept;
bool cutscene_skip_held() noexcept;
// The game reports each logic frame that runs an in-engine cutscene.
void note_cutscene_frame() noexcept;
// The main loop asks once per frame, after the game's update, whether the next frame starts at
// once and runs logic only: while this frame ran a cutscene and the skip button is held, up to
// cutscene_speed - 1 frames in a row do.
bool plan_fast_forward_frame() noexcept;
}
