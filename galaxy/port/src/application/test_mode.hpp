// Test builds (GALAXY_TEST_STAGE defined): with the environment variable GALAXY_TEST_LOG the game runs on
// virtual time, one step after the other as fast as the machine allows. Every loader, disc read and sound
// buffer due by a retrace has finished before the next one, input comes from a script, and the log receives a
// hash of all actors per step and of the pixels per picture. Two runs of one build give the same log.
#pragma once
#ifdef GALAXY_TEST_STAGE
#include "platform/native_ai.hpp"
#include "platform/native_input.hpp"
#include <cstdint>

namespace galaxy::application::test {
// GALAXY_TEST_LOG: the log file. GALAXY_TEST_INPUT: lines "FROM TO NAME [VALUE]" in steps since the start; NAME is
// a, b, c, z, plus, minus, home, spin, x, y (stick, -1 to 1), px or py (pointer, -1 to 1);
// stage VALUE writes the level, <stage>:<scenario>, to the file GALAXY_TEST_STAGE at the step FROM.
// GALAXY_TEST_END: the step that ends the run. GALAXY_TEST_SHOTS: "DIRECTORY EVERY", pictures as PPM files.
bool active();
// GALAXY_TEST_DRAIN: a step's drawing ends before the next step, so that every picture is shown at a fixed step.
// Without it, as in play, pictures may be repeated or dropped, but none may differ.
bool drains();
void start();
std::uint64_t now_ns();
// On the game thread, before it waits for a retrace: until the game's other threads sleep and the disc is quiet.
void settle();
// The wait itself: plays the sound due until then and moves the clock.
void advance(std::uint64_t target);
// On the thread that presents, before the swap.
void picture(int width, int height);
platform::AudioBackend& audio();
platform::InputBackend& input();
}
#endif
