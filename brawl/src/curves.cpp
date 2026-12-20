#include "gcrt/runtime.hpp"

#include <cstring>

// Virtual time counts guest loop back-edges. A pose has fixed traversals
// for this model plus variable key searches. Count the latter without
// evaluating curve values, interpolating or touching any output matrices.
namespace {
using u32 = std::uint32_t;
using gcrt::read16;
using gcrt::read32;

float real(u32 address) {
    const u32 bits = read32(address);
    float x;
    std::memcpy(&x, &bits, sizeof x);
    return x;
}

// 80194140, 8019426c, 801943dc start with a scaled estimate then walk
// to the pair of keys bracketing t. Find that pair with a binary search.
u32 search(u32 track, unsigned format, float t) {
    const int count = read16(track);
    if (count < 2) return 0;
    auto time = [=](int i) {
        if (format == 1) return float(gcrt::read8(track + 16 + 4 * i));
        if (format == 2) return std::int16_t(read16(track + 16 + 6 * i)) * (1.0f / 32);
        return real(track + 8 + 12 * i);
    };
    int lo = 0, hi = count - 1;
    const float first = time(lo);
    if (t <= first || t >= time(hi)) return 0;
    const float guess = real(track + 4) * ((t - first) * count);
    if (!(guess >= 0 && guess < count)) return 0;
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (time(mid) <= t) lo = mid;
        else hi = mid;
    }
    // The backwards search tests one key before taking its first back-edge.
    const int start = int(guess);
    return start > lo ? start - lo - 1 : lo - start;
}

// Read the same resource bindings and scale/rotation/translation layout
// as 8019b74c and 8019564c. Cached results have no key searches.
u32 variableEdges(u32 animation) {
    if (read32(read32(animation) + 0x38) != 0x8019b74c || read32(animation + 0x30)) return 0;
    const auto count = read32(animation + 0x10), bindings = read32(animation + 0x14);
    const auto resource = read32(animation + 0x2c);
    const auto dict = resource + read32(resource + 0x10);
    const float frame = real(animation + 0x18);
    u32 edges = 0;
    for (u32 i = 0; i < count; ++i) {
        const u32 index = read16(bindings + 2 * i);
        if (index & 0xc000) continue;
        const auto node = dict + read32(dict + 0x24 + 16 * index);
        const auto flags = read32(node + 4);
        const auto method = read32(0x8040a8f8 + ((flags >> 20) & 0x1c));
        auto field = node + 8;
        auto group = [&](unsigned format, unsigned constant, unsigned axes) {
            for (unsigned axis = 0; axis < axes; ++axis, field += 4) {
                if (!format || format > 3 || (flags & (1u << (constant + axis)))) continue;
                edges += search(node + read32(field), format, frame);
            }
        };
        if (method == 0x80195378 || method == 0x80195460 || method == 0x801954fc || method == 0x80195594)
            group((flags >> 25) & 3, 13, flags & 16 ? 1 : 3);
        if (method == 0x8019530c || method == 0x801953b8 || method == 0x80195460 || method == 0x80195594)
            group((flags >> 27) & 7, 16, 3);
        if (method == 0x80195280 || method == 0x801953b8 || method == 0x801954fc || method == 0x80195594)
            group(flags >> 30, 19, 3);
    }
    return edges;
}

struct Timing {
    u32 model, animation, resource, last, fixed;
    bool ready;
};
Timing history[32];

// Require one real evaluation on both backends, including after a gap.
// A new scene can allocate its objects at the same guest addresses.
Timing& timing(u32 model, u32 step) {
    const auto animation = read32(model + 0x124), resource = read32(model + 0xe8);
    static unsigned slot;
    for (auto& h : history) {
        if (h.model != model || h.animation != animation || h.resource != resource) continue;
        if (step - h.last > 1) h.ready = false;
        h.last = step;
        return h;
    }
    auto& h = history[slot++ % 32];
    h = {model, animation, resource, step, 0, false};
    return h;
}
} // namespace

// Only uninterrupted virtual-time evaluations supply loop counts.
void rememberPose(u32 model, u32 step, std::uint64_t elapsed) {
    auto& h = timing(model, step);
    if (gcrt::virtual_time) {
        if (!elapsed) return;
        const auto variable = variableEdges(h.animation);
        if (elapsed < variable) return;
        h.fixed = u32(elapsed - variable);
    }
    h.ready = true;
}

bool canFoldPose(u32 model, u32 step, u32& edges) {
    const auto& h = timing(model, step);
    if (!h.ready) return false;
    edges = gcrt::virtual_time ? h.fixed + variableEdges(h.animation) : 0;
    return true;
}
