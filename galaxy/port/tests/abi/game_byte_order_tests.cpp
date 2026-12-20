#include <Game/LiveActor/Binder.hpp>
#include <Game/Player/GhostPacket.hpp>
#include <JSystem/JGeometry/TVec.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace {
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "game byte order: %s\n", why); std::abort(); } }
// The two low bits are unnamed padding, as on the console.
template <class T> unsigned char raw(const T& value) { unsigned char byte; std::memcpy(&byte, &value, 1); return byte & 0xfc; }
}

int main() {
    // LiveActorUtil sets 0x20 for _2 and clears 0x80 for _0 through the raw byte.
    using BinderFlags = decltype(std::declval<Binder&>()._1EC);
    static_assert(sizeof(BinderFlags) == 1, "binder flags stay one byte");
    BinderFlags flags{};
    flags._0 = 1; require(raw(flags) == 0x80, "_0 is the top bit");
    flags = {}; flags._2 = 1; require(raw(flags) == 0x20, "_2 is bit 5");
    flags = {}; flags._5 = 1; require(raw(flags) == 0x04, "_5 is bit 2");

    unsigned char data[] = {0x12, 0x34, 0x89, 0xab, 0xcd, 0xef, 0xff, 0xfe, 0x00, 0x7f, 0x80, 0x01};
    GhostPacket packet(data, sizeof(data));
    s16 half = 0; packet.read(&half); require(half == 0x1234, "s16 is big-endian");
    u32 word = 0; packet.read(&word); require(word == 0x89abcdefu, "u32 is big-endian");
    TVec3s position; packet.read(&position);
    require(position.x == -2 && position.y == 0x7f && position.z == -32767, "positions are big-endian s16 triples");
    std::puts("binder flag bits and ghost packet words match the console");
}
