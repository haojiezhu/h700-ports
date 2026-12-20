#include "audit.hpp"

#include "gcbe/loader.h"
#include "gcbe/modules.hpp"
#include "gcrt/gx.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace audit {
namespace {
using u32 = std::uint32_t;
using u64 = unsigned long long;
using gcrt::read32;
const char* const folder = std::getenv("BRAWL_LOG");
std::FILE *trace, *actors;
unsigned step, picture, actorCount, groundCount, skins, randomCount, sounds, decisions, starts;
u32 actor[16];
u64 startCalls, gxBytes;

bool ram(u32 p, u32 length = 4) {
    return (p >= 0x80000000 && p < 0x81800000 && length <= 0x81800000 - p) ||
           (p >= 0x90000000 && p < 0x94000000 && length <= 0x94000000 - p);
}

float number(u32 address) {
    u32 bits = read32(address);
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

// Hash ordered events and raw blocks. Lengths and boundaries matter.
struct Hash {
    u64 value = 0xcbf29ce484222325ull;
    void add(u64 word) {
        value = (value ^ word) * 1099511628211ull;
        value = (value >> 27) | (value << 37);
    }
    void bytes(const void* data, std::size_t n) {
        add(n);
        const auto* p = static_cast<const std::uint8_t*>(data);
        while (n >= 8) {
            u64 word;
            std::memcpy(&word, p, 8);
            add(word);
            p += 8;
            n -= 8;
        }
        while (n--) add(*p++);
    }
    void block(u32 address, u32 length) {
        add(address);
        if (ram(address, length)) bytes(gcrt::host(address), length);
    }
};
Hash gx, randoms, audio, links, ai, stage, skin, clocks;

void matrices(Hash& hash, u32 model) {
    const u32 resource = read32(model + 0xe8);
    if (!ram(resource, 0x68)) return;
    const u32 table = resource + 0x40 + read32(resource + 0x64);
    if (!ram(table)) return;
    const u32 count = read32(table);
    hash.add(model);
    hash.add(count);
    if (count < 4096) hash.block(read32(model + 0xec), count * 48);
}

void openLog() {
    trace = std::fopen((std::string(folder) + "/trace.txt").c_str(), "w");
    actors = std::fopen((std::string(folder) + "/actors.txt").c_str(), "w");
    if (!trace || !actors) gcrt::fatal("cannot open BRAWL_LOG output");
    std::fprintf(trace, "# step picture index due seed draws rng sounds audio modules linked actors fighters result "
                        "flags ground skin full partial skipped calls ns movement hits control ai timers other "
                        "kinetic damage frame decisions intermediate direct starts\n");
    std::fprintf(actors, "# step task id status x y z dx dy damage\n");
    gcrt::gx_set_observer([](const std::uint8_t* bytes, std::size_t size, bool linked) {
        // A CPU write can submit several FIFO blocks. Ignore how those
        // blocks were batched, but retain the destination and all bytes.
        for (std::size_t i = 0; i < size; i += 32) {
            gx.add(linked);
            gx.bytes(bytes + i, 32);
        }
        gxBytes += size;
    });
}

struct State {
    Hash fighters, movement, kinetic, hits, damage, control, timers, other;

    void sample(u32 f) {
        fighters.block(f, 0xb00);
        const u32 accessor = read32(f + 0x60);
        if (!ram(accessor, 0xe0)) return;
        fighters.block(accessor, 0xe0);
        const u32 table = read32(accessor + 0xd8);
        if (!ram(table, 0xcc)) return;
        auto module = [table](u32 offset) { return read32(table + offset); };
        // Sample the actor's modules at the end of the step, after the
        // collision pass. Include hit records, stop timers and attachments.
        const u32 posture = module(0x0c), status = module(0x70);
        movement.block(posture, 0x84);
        movement.block(module(8), 0x198);
        movement.block(module(0x10), 0x58);
        movement.block(module(0x14), 0x40);
        hits.block(module(0x1c), 0x990);
        hits.block(module(0x20), 0x220);
        hits.block(module(0x24), 0x898);
        hits.block(module(0x28), 0x120);
        hits.block(module(0x30), 0x120);
        hits.block(module(0x3c), 0x64);
        hits.block(module(0x40), 0x34);
        timers.block(module(0x44), 0x24);
        timers.block(module(0xb8), 0x3c);
        control.block(module(0x5c), 0x1bc);
        control.block(status, 0x84);
        control.block(module(0x90), 0x200);
        other.block(module(0x84), 0x900);
        other.block(module(0x88), 0x130);
        for (unsigned k = 8; k < 0xcc; k += 4) other.block(module(k), 64);

        // Hitbox definitions live before the collision module, in the
        // attack array referenced from +0x30.
        const auto attack = module(0x1c);
        if (ram(attack, 0x34)) hits.block(read32(attack + 0x30), 0x2dc);
        const auto damageModule = module(0x38);
        damage.block(damageModule, 0x104);
        const auto damageList = ram(damageModule, 0x44) ? read32(damageModule + 0x40) : 0;
        damage.block(damageList, 0xac);

        const u32 k = module(0x7c);
        kinetic.block(k, 0x30);
        const auto energies = ram(k, 0x18) ? read32(k + 0x14) : 0;
        if (ram(energies, 0xac)) {
            kinetic.block(energies, 0xac);
            for (unsigned i = 0; i < 12; ++i) {
                const u32 entry = energies + 0x1c + 12 * i;
                if (read32(entry + 4) != 0xffffffff) kinetic.block(read32(entry), 0x30);
            }
        }

        if (!ram(posture, 0x24) || !ram(status, 0x38) || !ram(damageList, 0x10)) return;
        const float x = number(posture + 0xc), y = number(posture + 0x10);
        std::fprintf(actors, "%u %08x %u %u %.9g %.9g %.9g %.9g %.9g %.9g\n",
                     step, f, read32(f + 0x28), read32(status + 0x34), x, y, number(posture + 0x14),
                     x - number(posture + 0x18), y - number(posture + 0x1c), number(damageList + 0xc));
    }
};

void notifyLink(gc_ctx* c, unsigned kind) {
    if (!trace) return;
    const auto info = c->r[3];
    links.add(kind);
    links.add(info);
    if (ram(info)) links.add(read32(info));
}

void sound(gc_ctx* c, gc_func run, unsigned kind, unsigned words) {
    if (trace) {
        ++sounds;
        audio.add(kind);
        audio.bytes(c->r + 3, words * 4);
    }
    run(c);
    if (trace && kind != 3) audio.add(c->r[3]);
}
} // namespace

bool active = folder && *folder;
unsigned skipped, direct, full, partial;

void beginStep() {
    if (!trace) openLog();
    ++step;
    actorCount = groundCount = full = partial = skipped = direct = 0;
    startCalls = gcbe_calls;
}

void endStep(gc_ctx* c, u32 app, unsigned index, unsigned quota, bool intermediate) {
    Hash modules = links;
    unsigned loaded = 0;
    for (u32 p = read32(gcbe::kModuleList); ram(p, 64) && loaded < 512; p = read32(p + 4)) {
        modules.block(p, 64);
        ++loaded;
    }
    State state;
    for (unsigned n = 0; n < actorCount; ++n) state.sample(actor[n]);
    const u32 seed = read32(0x805a00bc);
    const u32 global = read32(0x805a00e0);
    const u32 clock = ram(global) ? read32(global) : 0;
    const u32 frame = ram(clock, 8) ? read32(clock + 4) : 0;
    state.timers.block(clock, 0x1c);
    state.timers.block(0x804953b0, 32);

    std::fprintf(trace, "S %u %u %u %u %08x %u %016llx %u %016llx %u %016llx %u %016llx %u %08x",
                 step, picture, index, quota, seed, randomCount, randoms.value, sounds, audio.value,
                 loaded, modules.value, actorCount, state.fighters.value, c->r[3], read32(app + 0xec));
    std::fprintf(trace, " %u %u %u %u %u %llu %llu", groundCount, skins, full, partial, skipped,
                 gcbe_calls - startCalls, static_cast<u64>(gcrt::now_ns()));
    std::fprintf(trace, " %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %u %u %u %u %u\n",
                 state.movement.value, state.hits.value, state.control.value, ai.value, state.timers.value,
                 state.other.value, state.kinetic.value, state.damage.value, frame, decisions,
                 unsigned(intermediate), direct, starts);
    // Events between steps (including drawing) belong to the next sample.
    links = randoms = audio = ai = {};
    randomCount = sounds = decisions = starts = skins = 0;
}

void groundClock(u32 ground) {
    ++groundCount;
    const auto count = read32(ground + 0x58), models = read32(ground + 0x44);
    for (unsigned i = 0; i < count; ++i) {
        const u32 model = read32(models + 4 * i);
        clocks.add(model);
        for (u32 j = 0x124; j <= 0x138; j += 4) {
            const auto animation = read32(model + j);
            clocks.add(animation);
            if (ram(animation, 0x20)) clocks.block(animation + 0x18, 8);
        }
    }
}

void groundPose(u32 ground) {
    const auto count = read32(ground + 0x58), models = read32(ground + 0x44);
    for (unsigned i = 0; i < count; ++i) matrices(stage, read32(models + 4 * i));
}

void endPicture(unsigned recovered, std::uint64_t extraCalls) {
    if (!trace) return;
    std::fprintf(trace, "D %u %u %llu %016llx %016llx %016llx %016llx %u %llu\n", step, ++picture,
                 gxBytes, gx.value, stage.value, skin.value, clocks.value, recovered, static_cast<u64>(extraCalls));
    gx = stage = skin = clocks = {};
    gxBytes = 0;
}

extern "C" void wrap_BrawlFighter(gc_ctx* c, gc_func run) {
    if (trace) {
        if (actorCount == 16) gcrt::fatal("too many fighter tasks for BRAWL_LOG");
        actor[actorCount++] = c->r[3];
    }
    run(c);
}

extern "C" void wrap_BrawlAI(gc_ctx* c, gc_func run) {
    const auto p = c->r[3];
    run(c);
    if (trace) {
        ++decisions;
        ai.block(p, 0xc5c);
    }
}

extern "C" void wrap_BrawlSkin(gc_ctx* c, gc_func run) {
    const auto model = c->r[3];
    run(c);
    if (trace) {
        ++skins;
        matrices(skin, model);
    }
}

extern "C" void wrap_BrawlRandom(gc_ctx* c, gc_func run) {
    const auto p = c->r[3];
    run(c);
    if (trace) {
        ++randomCount;
        randoms.add(p);
        randoms.add(c->r[3]);
    }
}
extern "C" void wrap_BrawlSound(gc_ctx* c, gc_func run) { sound(c, run, 1, 6); }
extern "C" void wrap_BrawlSound3D(gc_ctx* c, gc_func run) { sound(c, run, 2, 7); }
extern "C" void wrap_BrawlMusic(gc_ctx* c, gc_func run) { sound(c, run, 3, 4); }

extern "C" void wrap_BrawlVoice(gc_ctx* c, gc_func run) {
    const auto voice = c->r[3], state = c->r[4];
    if (trace && state && !gcrt::read16(voice + 0x38)) {
        ++starts;
        audio.add(4);
        audio.add(voice);
        audio.add(state);
    }
    run(c);
}

extern "C" void wrap_BrawlLink(gc_ctx* c, gc_func run) {
    notifyLink(c, 1);
    run(c);
}
extern "C" void wrap_BrawlUnlink(gc_ctx* c, gc_func run) {
    notifyLink(c, 2);
    run(c);
}
} // namespace audit
