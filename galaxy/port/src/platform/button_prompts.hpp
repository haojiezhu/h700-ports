#pragma once

#include "platform/port_options.hpp"
#include <cstddef>

namespace galaxy::assets { class BmgFile; }

namespace galaxy::platform {
// The game's Wii button prompts show the handheld controls they are mapped to.

// PortMaster's stick count picks stick or D-pad glyphs. Set it before the game boots.
void set_prompt_sticks(unsigned sticks);
// The A, B, shake and Z glyphs and the talk icon show each control's first button. Set it before
// the game boots.
void set_prompt_controls(const ControlMap& controls);

// Redraws PictureFont.brfnt's button glyphs in place, before the font is attached. A font of
// another shape is left unchanged and reported.
void draw_button_glyphs(void* font, std::size_t size);

// Redraws the talk icon's A button (IconAButton.arc) in place, before the layout uses it.
// Other textures are left unchanged.
void draw_button_texture(const char* name, void* texture, std::size_t size);

// Points each message's Remote icon at the control its text describes and drops the minus
// button from "minus or plus" pause prompts.
void adapt_button_prompts(assets::BmgFile& messages);
}
