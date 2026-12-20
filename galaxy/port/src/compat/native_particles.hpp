#pragma once
#include "assets/byte_view.hpp"
#include <array>
#include <cstddef>
class JPAResourceManager;
namespace galaxy::compat {
void load_native_jpac(const void *, std::size_t, JPAResourceManager &);
std::array<assets::ByteView, 2> native_particle_vertices();
std::array<assets::ByteView, 2> native_particle_lists();
}
