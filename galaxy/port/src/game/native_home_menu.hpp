#pragma once
#include <cstdint>
#include <vector>
namespace galaxy::platform {
struct HomeMenuVertex { float x,y; std::uint8_t r,g,b,a; };
std::vector<HomeMenuVertex> home_menu_geometry();
void shutdown_native_home_menu() noexcept;
}
