// SDK functions replaced by runtime implementations (hle_<name>) wherever their code matches
// by length and hash; shared by the C emitter and the AArch64 backend.
#pragma once

#include "image.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

namespace gcr {

// SDK functions replaced by runtime implementations (runtime/src/natives.cpp, os.cpp)
// wherever their code matches: same length in words and the same FNV-1a hash of its
// big-endian bytes. The cache-maintenance loops (DCInvalidateRange, DCFlushRange,
// DCStoreRange, their NoSync forms, ICInvalidateRange) only issue cache and sync
// instructions, and the runtime keeps no caches: they are no-ops.
struct Native {
    const char* name;
    std::uint32_t length;   // in instruction words
    std::uint64_t hash;
    // Where the function sits in Luigi's Mansion (GLME01): the natives test copies it from
    // that game's main.dol to the same address, so relative calls between replaced functions
    // keep their targets. Zero for the no-ops, which the test leaves out.
    std::uint32_t address = 0;
    // Functions the replacement assumes at these offsets from its start (the targets of its
    // calls): a match also needs them there.
    std::vector<std::pair<const char*, std::int32_t>> callees = {};
    // Matched only as a callee and placed in the test image; never replaced.
    bool support = false;
    // The address is in Super Mario Sunshine (GMSE01) instead, whose main.dol the test reads.
    bool sunshine = false;
    // The hash ignores the low halves of addi and addis, which hold the function's own address.
    bool own_address = false;
    // Calls to it return twice (OSSaveContext), as the configuration's save_context.
    bool save_context = false;
    // The hash also ignores b and bl displacements.
    bool branches = false;
    // Not replaced: the empty function its bl at this word offset calls becomes hle_<name>.
    std::uint32_t hook = 0;
    // The address is in New Super Mario Bros. Wii (SMNE01 rev 2) instead, whose main.dol the test reads.
    bool wii = false;
    // Not replaced: hle_<name>(c, start) runs at its entry, then its own code.
    bool entry = false;
    // With entry: hle_<name> returns a word, and nonzero leaves the function's own code out.
    bool gate = false;
    // The replacement reads the return address its caller saved in its frame.
    bool reads_frame = false;
    // The replacement reads its own return address: the code calling it.
    bool reads_link = false;
};
inline const std::vector<Native>& natives() {
    static const std::vector<Native> table = {
        {"Nop", 12, 0xe9a85c93393f51a2ull},   // dcbi
        {"Nop", 13, 0xf61bc4c7797677cbull},   // dcbf, sc
        {"Nop", 13, 0xb51ef5ff50c2888bull},   // dcbst, sc
        {"Nop", 12, 0x3bf1d077618b7a05ull},   // dcbf
        {"Nop", 14, 0x732b427446a14e9bull},   // icbi, sync, isync
        // RealMode (OSInit): rfi into a BAT setup routine, which returns to lr. LM's SDK lacks it.
        {"Nop", 6, 0xd627d276e5f441cdull},
        // PSMTXConcat, with Unit01 at 0x804D7EC0 (verified {0, 1}).
        {"PSMTXConcat", 51, 0xe1920cf46b2e6ba9ull, 0x801E1C00u},
        // The same operations in an earlier Wii SDK's order (Super Smash Bros. Brawl).
        {"PSMTXConcat", 51, 0xfb59e052ed115e1cull},
        // PSVEC functions. Normalize reads its constants through r2.
        {"PSVECAdd", 9, 0x4e12e953c55ebcc6ull, 0x801E2604u},
        {"PSVECSubtract", 9, 0xc512e4a523a86756ull, 0x801E2628u},
        {"PSVECScale", 8, 0x526a2ed552021b9dull, 0x801E264Cu},
        {"PSVECNormalize", 18, 0x1b105c3f1ccd0be2ull, 0x801E266Cu},
        {"PSVECSquareMag", 6, 0x071bc586521686d5ull, 0x801E26B4u},
        {"PSVECCrossProduct", 15, 0x791fcd579bc15a2dull, 0x801E2778u},
        // PSVECMag: PSVECSquareMag (called 0x28 bytes back), then three Newton steps on the
        // reciprocal square root with the 0, 0.5 and 3.0 constants it reads through r2.
        {"PSVECMag", 34, 0x9caad3f143f882aeull, 0x801E26D0u, {{"PSVECSquareMag", -0x1C}}},
        // The GX library's matrix writers: a 3x4 matrix, or its 3x3 part, stored to r4 (the
        // write-gather pipe in GXLoadPosMtxImm and GXLoadNrmMtxImm) with paired-single stores.
        {"WriteMTXPS4x3", 13, 0x1d8ae6deb52ce135ull, 0x801FA0D8u},
        {"WriteMTXPS3x3from3x4", 13, 0xd7ee603c6fc9a035ull, 0x801FA10Cu},
        // Luigi's Mansion game code. VecNormalizeSafe(src = r3, dst = r4): src / PSVECMag(src),
        // or the r2 zero vector below the r2 threshold.
        {"VecNormalizeSafe", 33, 0x1774485574e4b210ull, 0x800781F8u, {{"PSVECMag", 0x16A4D8}, {"PSVECSquareMag", 0x16A4BC}}},
        // NameHashFind(set = r3, name = r4): hashes the name (h = h * 256 + signed byte, modulo
        // 33554393) and returns the index of the 12-byte entry holding that hash, or -1.
        {"NameHashFind", 35, 0x0a89ae810df9e534ull, 0x800BCD5Cu},
        // NameParamGet(set = r3, record = r4, name = r5, out = r6): the named field of a record,
        // masked and shifted, through NameHashFind (called 0x2AC bytes ahead).
        {"NameParamGet", 39, 0xbb5fb9ed494d050full, 0x800BCA88u, {{"NameHashFind", 0x2D4}}},
        // FindEntryByKey(key = r3): of the 128 16-byte entries from base + 4 (base = word 2 of
        // the object that r13 + 0xD00 points to, through EntryRange and EntryRangeFrom), the
        // first of type 2 (+4) whose object (+0) holds key at +0x808, through EntryKey; returns
        // that object or 0, with r4 = base.
        {"FindEntryByKey", 43, 0xcbd07d63414578a4ull, 0x80097F00u,
         {{"EntryRange", 0x519E0}, {"EntryRangeFrom", 0x4DB00}, {"EntryKey", 0x51D5C}}},
        {"EntryRange", 13, 0xe59fbdc0b398ce33ull, 0x800E98E0u, {}, true},
        {"EntryRangeFrom", 5, 0x3cb617eefc8a3b09ull, 0x800E5A00u, {}, true},
        {"EntryKey", 7, 0xd36f356ba97bc390ull, 0x800E9C5Cu, {}, true},
        // MSL's single-precision sine and cosine (trigf.c) in Super Mario Sunshine: the argument
        // reduced by the nearest multiple of pi/2, then a polynomial picked by quadrant, with
        // the constants read through r2 and from the game's tables.
        {"sinf", 105, 0x43a71a02e94cc073ull, 0x8033C7E4u, {{"fabsf", -0x5C0}}, false, true},
        {"cosf", 101, 0x8c9c2212b77d1f7cull, 0x8033C650u, {{"fabsf", -0x42C}}, false, true},
        {"fabsf", 2, 0x82c9549d12bf368bull, 0x8033C224u, {}, true, true},
        // The OS context switch (os.cpp), the same in every game checked: LM, SMS, TWW, Pikmin 2,
        // Mario Party 4, Animal Crossing, Twilight Princess, RE4 and its preview disc. Newer SDKs
        // compare the interrupted address with ble/bge where LM's has blt/bgt.
        {"OSSaveContext", 32, 0x3ceb7c42d7aa573full, 0, {}, false, false, false, true},
        {"OSLoadContext", 54, 0xf64e7ffb0cdbb98eull, 0, {}, false, false, true},
        {"OSLoadContext", 54, 0x4a074bf3b107809aull, 0, {}, false, false, true},
        // Mario Party 4's coroutines (process.c): gcsetjmp returns twice like OSSaveContext.
        {"gcsetjmp", 29, 0x5db3a0e46e86b404ull, 0, {}, false, false, false, true},
        {"gclongjmp", 32, 0x43e4594820690c1eull},
        // REL modules: the debugger hooks that OSLink and OSUnlink call once a module's
        // relocations are applied or undone (OSNotifyLink, OSNotifyUnlink: empty functions).
        // The runtime translates the linked modules there. Newer SDKs (Wind Waker, Twilight
        // Princess, the Wii SDK) link in a static Link; the 2002 SDK (Animal Crossing, Mario
        // Party 4) inlines it.
        {"OSNotifyLink", 184, 0xf96eaf7d16917d70ull, 0, {}, false, false, true, false, true, 174},
        {"OSNotifyUnlink", 117, 0xde950d7dc5db0d89ull, 0, {}, false, false, true, false, true, 30},
        {"OSNotifyLink", 148, 0xdb387159d3161281ull, 0, {}, false, false, true, false, true, 139},
        {"OSNotifyUnlink", 37, 0x31fad102be6ca48eull, 0, {}, false, false, true, false, true, 29},
        // The Wii SDK's, from New Super Mario Bros. Wii.
        {"OSNotifyLink", 186, 0x4092729fd98ffae9ull, 0, {}, false, false, true, false, true, 176},
        {"OSNotifyUnlink", 117, 0xbe02d31c39783666ull, 0, {}, false, false, true, false, true, 30},
        // An earlier Wii SDK's, from Super Smash Bros. Brawl.
        {"OSNotifyLink", 184, 0x0cd0f546c1181cfdull, 0, {}, false, false, true, false, true, 174},
        {"OSNotifyUnlink", 116, 0x1c9a0ad99b47d376ull, 0, {}, false, false, true, false, true, 30},
        // AXFX's high-quality reverb callback (bufferUpdate = r3, state = r4), 3 channels by 96
        // samples: early reflections, pre-delay, 3 combs, 2 all-passes, low-pass, all-pass,
        // crosstalk. Its register saves go through _savegpr_25 and _restgpr_25.
        {"ReverbHiExp", 329, 0xd304bc91c2f7da89ull, 0x801A3880u,
         {{"savegpr_25", 0x1394EC}, {"restgpr_25", 0x139538}}, false, false, false, false, true, 0, true, false, false, true},
        {"savegpr_25", 8, 0x54517949c4d7c430ull, 0x802DCD6Cu, {}, true, false, false, false, false, 0, true},
        {"restgpr_25", 8, 0x42d481c008333620ull, 0x802DCDB8u, {}, true, false, false, false, false, 0, true},
        // The same operations in another order, with the constants elsewhere, from Super Smash Bros. Brawl.
        {"ReverbHiExpBrawl", 326, 0xf08b3dffba828916ull, 0,
         {{"savegpr_25", 0x1EE8C0}, {"restgpr_25", 0x1EE90C}}, false, false, false, false, true, 0, true, false, false, true},
        // ReverbHiExp may still run on the reverb worker (runtime/src/natives.cpp): these join it first.
        // AXFX's high-quality reverb settings, the two settings calls over it, and shutdown.
        {"ReverbJoin", 103, 0x0c29b15676898f17ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 52, 0x1260b99a8be30b01ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 45, 0x7b6939435b4b6561ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 21, 0x2655dd7702a25808ull, 0, {}, false, false, true, false, true, 0, false, true},
        // AXRegisterAuxACallback, AXRegisterAuxBCallback, AXRegisterAuxCCallback.
        {"ReverbJoin", 25, 0x6dbc25ae0e439878ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 25, 0x32ff6e6e15bb8520ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 25, 0x8b7ba16df961d518ull, 0, {}, false, false, true, false, true, 0, false, true},
        // Brawl's settings (its calls over them and its shutdown match above) and AXRegisterAux*Callback.
        {"ReverbJoin", 103, 0x53276222879edfdfull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 25, 0x6c1bda76c2ee0338ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 25, 0xfef0516c543bab00ull, 0, {}, false, false, true, false, true, 0, false, true},
        {"ReverbJoin", 25, 0x87036d36d8b4d558ull, 0, {}, false, false, true, false, true, 0, false, true},
        // nw4r AxManager::AuxCallbackFunc(buffers = r3, bus = r4): calls each FX of the bus's list, whose
        // address its code holds.
        {"AuxFxEnter", 247, 0x5c12d04961939f4full, 0, {}, false, false, true, false, true, 0, false, true},
        {"AuxFxEnter", 182, 0x8fcf380701cec5b5ull, 0, {}, false, false, true, false, true, 0, false, true},   // Brawl
        // New Super Mario Bros. Wii's draw pass, 0x800B64E0: calls the function word 0 of r3
        // points to, if any, then the 2D pass. A draw rate leaves it out of undrawn frames.
        {"DrawPass", 13, 0x51c6799855658b1full, 0, {}, false, false, false, false, false, 0, false, false, false, false, true},
        // Its world map scene's draw, in a REL module: for one tick, enters the copy of the screen
        // that the map's menu then shows as its background. That tick has to draw.
        {"MapCapture", 41, 0x0ede004c24ccd0d3ull},
        // Its EGG::LightTextureManager::drawAndCaptureTexture, 0x802CD4B0: left out while the lights
        // hold still (runtime/src/light_maps.cpp).
        {"LightMaps", 304, 0x4ffbebfbb9f78efbull, 0, {}, false, false, false, false, false, 0, false, true, true},
    };
    return table;
}
// FNV-1a over the big-endian bytes of length words from at.
inline std::uint64_t code_hash(const Image& image, std::uint32_t at, std::uint32_t length, bool own_address = false,
                               bool branches = false) {
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint32_t k = 0; k < length; ++k) {
        std::uint32_t word = image.read32(at + 4 * k);
        if (own_address && (word >> 26 == 14 || word >> 26 == 15)) word &= 0xFFFF0000u;
        if (branches && word >> 26 == 18) word &= 0xFC000003u;
        for (int shift = 24; shift >= 0; shift -= 8) {
            h ^= (word >> shift) & 0xFF;
            h *= 1099511628211ull;
        }
    }
    return h;
}
inline bool native_at(const Image& image, std::uint32_t at, const Native& native) {
    return code_hash(image, at, native.length, native.own_address, native.branches) == native.hash;
}
inline const Native* native_for(const Image& image, std::uint32_t start, std::uint32_t end) {
    const std::size_t n = (end - start) / 4;
    for (const auto& nat : natives()) {
        if (nat.support || nat.hook || nat.entry || nat.length != n || !native_at(image, start, nat)) continue;
        bool callees = true;
        for (const auto& [name, offset] : nat.callees)
            for (const auto& other : natives())
                if (!std::strcmp(other.name, name) && !native_at(image, start + static_cast<std::uint32_t>(offset), other))
                    callees = false;
        if (callees) return &nat;
    }
    return nullptr;
}
inline const Native* entry_for(const Image& image, std::uint32_t start, std::uint32_t end) {
    const std::size_t n = (end - start) / 4;
    for (const auto& nat : natives())
        if (nat.entry && nat.length == n && native_at(image, start, nat)) return &nat;
    return nullptr;
}
// For a function matching a hook entry: the hook's name and the address of the empty
// function (a lone blr) its bl calls.
inline const Native* hook_for(const Image& image, std::uint32_t start, std::uint32_t end, std::uint32_t& target) {
    const std::size_t n = (end - start) / 4;
    for (const auto& nat : natives()) {
        if (!nat.hook || nat.length != n || !native_at(image, start, nat)) continue;
        const std::uint32_t at = start + 4 * nat.hook, word = image.read32(at);
        if ((word & 0xFC000003u) != 0x48000001u) continue;
        std::uint32_t li = word & 0x03FFFFFCu;
        if (li & 0x02000000u) li |= 0xFC000000u;
        target = at + li;
        if (image.in_text(target) && image.read32(target) == 0x4E800020u) return &nat;
    }
    return nullptr;
}

} // namespace gcr
