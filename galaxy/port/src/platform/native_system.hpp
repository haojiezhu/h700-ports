#pragma once

namespace galaxy::platform {
// The Wii's TV aspect setting. Set it before the game boots; the game reads it throughout.
void set_widescreen(bool widescreen);
// How many screen units the 16:9 setting spans across, of 456 down: the game's 832, or fewer for
// a shape between 4:3 and 16:9, which Petari patch 0205 then gives the game's widescreen camera,
// layouts and effects. Set it before the game boots.
void set_wide_screen_width(int units);
int wide_screen_width();

// Port settings, kept in settings.txt in the save directory. Load them before the game boots.
void load_settings(const char* save_directory);

// How far the pointer reaches to collect Star Bits (Petari patch 0196): 1 is the game's own reach,
// 2 to 4 widen it, 5 collects every Star Bit on screen. Changes are saved at once.
constexpr int star_bit_reach_levels = 5;
int star_bit_reach();
void set_star_bit_reach(int level);

// How fast the controls move the pointer, from the pause menu's Options: 3 is the port's own
// speed, 1 and 2 slower, 4 and 5 faster. Changes are saved at once.
constexpr int pointer_speed_levels = 5;
int pointer_speed();
void set_pointer_speed(int level);

// The USA disc holds the first three languages and a PAL disc more. The game loads its text at
// boot, so a change is saved at once and shows at the next start: language() is this run's,
// next_language() the saved one.
enum class Language { english, spanish, french, german, italian };
constexpr int language_count = 5;
Language language();
Language next_language();
void set_next_language(Language value);

// Reads which disc gamedata holds from its language folders. Call after load_settings: a saved
// language this disc lacks becomes English.
void find_languages(const char* gamedata);
bool european_disc();
// The disc's language after value, wrapping around.
Language language_after(Language value);
// This run's language folder, such as "UsEnglish".
const char* language_folder();

// settings.txt only: swap_r=1 and swap_l=1 exchange R1 with R2 and L1 with L2.
bool swap_right_buttons();
bool swap_left_buttons();
}
