// Skips EGG::LightTextureManager::drawAndCaptureTexture (New Super Mario Bros. Wii) while nothing it
// reads has changed. Every picture the game redraws all its light maps, the 32x32 textures its models
// are lit with, below the visible EFB and copies each one out: 20 render passes' worth of small draws
// and copies in World 1-1, for the same pictures again and again while the lights hold still.
//
// The key covers what the function reads: the manager, each light map, the light set they point at and
// the EGG statics it uses. Objects are taken whole, as their heap blocks (the expanded heap's header
// before each gives its size), but for the lights: of those only what the draw reads, as their
// positions move with the camera. Same method as light_texture_cache.cpp in WiiCompiled (GPL-3.0).
//
// The last copies stay valid while nothing writes to their memory. The scene that is drawn leaves them
// alone, but another may use the memory, and a level entered again can have its objects at the same
// places: after a pause in the calls the maps are drawn anew.
// GCRT_LIGHT_MAPS=0 always draws them.
#include "gcrt/runtime.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gcrt {
namespace {

// EGG::Frustum::sGlobalOffset to EGG::StateGX::s_optimize, from r13.
constexpr std::uint32_t kStatics = 0u - 0x47C0u, kStaticsSize = 0x98;
constexpr std::uint32_t kMaxBlock = 0x10000, kUnknownBlock = 0x100;
constexpr std::uint64_t kPause = 60750000 / 4;   // a quarter of a second of the Wii's timebase

struct Hash {
    std::uint64_t value = 0x9E3779B97F4A7C15ull;
    void word(std::uint64_t w) {
        const auto m = static_cast<unsigned __int128>(value ^ w) * 0xD6E8FEB86659FD93ull;
        value = static_cast<std::uint64_t>(m) ^ static_cast<std::uint64_t>(m >> 64);
    }
    void bytes(std::uint32_t at, std::uint32_t size) {
        const std::uint8_t* p = host(at);
        std::uint64_t w;
        for (; size >= 8; size -= 8, p += 8) {
            std::memcpy(&w, p, 8);
            word(w);
        }
        w = 0;
        std::memcpy(&w, p, size);
        word(w ^ std::uint64_t(size) << 56);
    }
};

bool in_ram(std::uint32_t at, std::uint32_t size) {
    return (at >> 28 == 8 || at >> 28 == 9) && phys_ok(at, size);
}

bool object(Hash& hash, std::uint32_t at) {
    if (!in_ram(at - 0x10, 0x10)) return false;
    std::uint32_t size = kUnknownBlock;
    if (read16(at - 0x10) == 0x5544) {   // 'UD', a used block
        const std::uint32_t block = read32(at - 0xC);
        if (block && block <= kMaxBlock) size = block;
    }
    if (!in_ram(at, size)) return false;
    hash.word(at);
    hash.bytes(at, size);
    return true;
}

using Directions = std::vector<float>;

struct Key {
    std::uint64_t hash = 0;
    Directions directions;   // the lights' in view space
};

bool light(Hash& hash, Directions& directions, std::uint32_t at) {
    if (!in_ram(at, 0xA4)) return false;
    hash.word(std::uint64_t(at) << 32 | read16(at + 4));             // index
    hash.word(std::uint64_t(read32(at + 0x30)) << 32 | read32(at + 0x38));   // intensity, colour
    hash.word(std::uint64_t(read16(at + 0x68)) << 32 | read32(at + 0x78));   // flags, final colour
    for (std::uint32_t i = 0; i < 3; ++i) {
        const std::uint32_t word = read32(at + 0x94 + 4 * i);
        float value;
        std::memcpy(&value, &word, 4);
        directions.push_back(value);
    }
    return true;
}

bool key_of(const gc_ctx* c, Key& key) {
    const std::uint32_t manager = c->r[3], statics = c->r[13] + kStatics;
    Hash hash;
    key.directions.clear();
    for (int f = 1; f <= 4; ++f) {
        std::uint64_t bits;
        std::memcpy(&bits, &c->f[f], 8);
        hash.word(bits);
    }
    if (!in_ram(statics, kStaticsSize)) return false;
    hash.bytes(statics, kStaticsSize);
    if (!object(hash, manager) || !object(hash, read32(manager + 0xC))) return false;
    const std::uint32_t count = read16(manager + 6), maps = read32(manager + 8);
    if (count > 64 || !object(hash, maps)) return false;
    std::uint32_t last_set = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t map = read32(maps + 4 * i);
        if (!object(hash, map)) return false;
        const std::uint32_t set = read32(map + 0x30);
        if (set == last_set) continue;   // they usually share one
        last_set = set;
        if (!object(hash, set)) return false;
        const std::uint32_t lights = read32(set + 0x18), n = read16(set + 0x14), owner = read32(set + 0xC);
        if (n > 256 || !object(hash, lights) || !object(hash, owner) || !object(hash, read32(owner + 0xC))) return false;
        for (std::uint32_t l = 0; l < n; ++l)
            if (const std::uint32_t at = read32(lights + 4 * l); at && !light(hash, key.directions, at)) return false;
    }
    key.hash = hash.value;
    return true;
}

// To within what a 32x32 map can show: a direction comes from positions that move with the camera, so
// its last bits change.
bool same(const Directions& a, const Directions& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!(std::abs(a[i] - b[i]) <= 1.0f / 256.0f)) return false;
    return true;
}

// What the function does first: nothing when light maps are off, drawn already or none; otherwise it
// marks them drawn for this screen.
bool mark_drawn(std::uint32_t manager) {
    if (!(read8(manager + 4) & 0x10) || !read16(manager + 6)) return false;
    const std::uint32_t screen = read8(read32(manager + 0xC) + 0x1D), drawn = read32(manager + 0x10);
    const std::uint32_t bit = screen < 32 ? 1u << screen : 0;
    if (drawn & bit) return false;
    write32(manager + 0x10, drawn | bit);
    return true;
}

struct Maps {
    std::uint32_t manager = 0;
    bool valid = false;
    Key drawn;
    std::uint64_t calls = 0, skipped = 0, last_call = 0;
};

} // namespace
} // namespace gcrt

using namespace gcrt;

extern "C" std::uint32_t hle_LightMaps(gc_ctx* c, std::uint32_t) {
    static const bool off = [] {
        const char* v = std::getenv("GCRT_LIGHT_MAPS");
        return v && !std::strcmp(v, "0");
    }();
    if (off) return 0;
    static std::array<Maps, 4> all;   // the game keeps one manager per scene layer
    Maps* maps = &all.back();
    for (Maps& m : all)
        if (m.manager == c->r[3] || !m.manager) {
            maps = &m;
            break;
        }
    const std::uint64_t now = timebase();
    if (maps->manager != c->r[3] || now - maps->last_call > kPause) maps->valid = false;
    maps->manager = c->r[3];
    maps->last_call = now;
    static Key key;
    const bool keyed = key_of(c, key);
    const bool repeat = keyed && maps->valid && key.hash == maps->drawn.hash && same(key.directions, maps->drawn.directions);
    if (++maps->calls % 600 == 0 && verbosity > 0)
        log("light maps %08x: %llu of %llu calls skipped (keyed %d repeat %d)\n", maps->manager,
            static_cast<unsigned long long>(maps->skipped), static_cast<unsigned long long>(maps->calls), keyed, repeat);
    if (repeat && mark_drawn(maps->manager)) {
        ++maps->skipped;
        return 1;
    }
    maps->valid = keyed;
    if (!repeat) std::swap(maps->drawn, key);
    return 0;
}
