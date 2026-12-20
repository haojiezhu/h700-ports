#include "audit.hpp"

#include "gcbe/loader.h"
#include "gcbe/modules.hpp"
#include <cstdlib>
#include <cstring>

void processTasks(gc_ctx* c);
void rememberPose(std::uint32_t model, std::uint32_t step, std::uint64_t elapsed);
bool canFoldPose(std::uint32_t model, std::uint32_t step, std::uint32_t& edges);

namespace {
using u32 = std::uint32_t;
using gcrt::read8;
using gcrt::read32;
using gcrt::write8;

const char* const setting = std::getenv("BRAWL_GATE");
const bool enabled = !setting || std::strcmp(setting, "0");

// Only the ordinary pad path (800172dc) supplies a valid quota. Check the
// guest's own final accumulator and step index before trusting the prediction.
struct Batch {
    u32 app = 0, count = 0, residue = 0, index = 0;
};
// 8001730c subtracts the cost then adds 60 while the result is <= 0.
constexpr Batch schedule(u32 app, u32 phase, u32 rate, u32 fields) {
    if (!fields || fields > 3) return {};
    const auto cost = fields * rate;
    const auto count = cost >= phase ? 1 + (cost - phase) / 60 : 0;
    if (!count || count > 3) return {};
    return {app, count, phase + 60 * count - cost, 0};
}

constexpr bool checkSchedule() {
    // Compare with the signed loop, including exact zero and three updates.
    for (int rate = 50; rate <= 60; rate += 10) {
        for (int phase = 1; phase <= 60; ++phase) {
            for (int fields = 1; fields <= 3; ++fields) {
                int residue = phase - rate * fields;
                u32 steps = 0;
                while (residue <= 0) {
                    ++steps;
                    residue += 60;
                }
                const auto b = schedule(1, phase, rate, fields);
                if (b.count != steps || (steps && b.residue != u32(residue))) return false;
            }
        }
    }
    return true;
}
static_assert(checkSchedule(), "step quota and accumulator disagree");

Batch batch;
bool intermediate;
u32 stepSerial;

bool canContinue(u32 app) {
    // Both current and next mode must allow running. Be conservative during
    // transitions and when the special input path can terminate the batch.
    if (!app || (read32(app + 0xec) & 0xffc40000) != 0x40000) return false;
    const u32 input = read32(0x805a00d0);
    const u32 mode = input ? read32(input + 0x18) : 0;
    return !mode || read32(mode) != 1;
}

// A pending pose is normally superseded by the next step. Keep the task ID
// too, since a scene transition can destroy a ground and reuse its address.
struct Pending {
    u32 ground, id, model;
};
Pending pending[32];
unsigned outstanding;

// Compare backdrop vtables relative to the live REL header. The module
// can be placed differently when a different set of fighters is loaded.
bool background(u32 type) {
    if (read32(type + 0x13c) != 0x80975b90) return false;
    for (u32 module = read32(gcbe::kModuleList); module; module = read32(module + 4)) {
        if (read32(module) == 57) return type == module + 0x12db0; // grHalberdBg
    }
    return false;
}

u32 eligibleModel(u32 ground) {
    const auto type = read32(ground + 0x3c);
    // The static pass also writes stack scratch later copied into attack
    // flags. Keep it, and any grounds with an attached object.
    if (!read32(ground + 0x40)) return 0;
    if (read32(ground + 0x58) != 1 || read32(ground + 0x14c)) return 0;
    const u32 models = read32(ground + 0x44);
    if (!models) return 0;
    const u32 model = read32(models);
    if (!model || read32(model) != 0x804663c8 || read32(model + 0xd4) || !read32(model + 0x124)) return 0;
    const auto callback = read32(model + 0x11c);
    if (type == 0x80b38ec8) return callback == ground + 0xd0 ? model : 0; // grMadein
    return !callback && background(type) ? model : 0;
}

void supersede(u32 ground) {
    for (unsigned i = 0; i < outstanding; ++i) {
        if (pending[i].ground == ground) {
            pending[i] = pending[--outstanding];
            return;
        }
    }
}

// Normally empty. If the batch was shortened or the stage was suspended,
// finish before renderPre. Find a live task before dereferencing anything.
unsigned finishPending(gc_ctx* c) {
    const u32 app = c->r[3], lr = c->lr, scheduler = read32(app + 0xd8);
    unsigned recovered = 0;
    while (outstanding) {
        const auto item = pending[--outstanding];
        for (unsigned priority = 0; priority < 17; ++priority) {
            u32 task = read32(scheduler + 0x14 + 4 * priority);
            while (task && task != item.ground) task = read32(task + 8);
            if (!task) continue;
            if (read32(task + 0x28) == item.id && eligibleModel(task) == item.model) {
                write8(task + 0x6c, read8(task + 0x6c) & ~2);
                c->r[3] = task;
                gc_call(c, 0x8096a9f4);
                ++recovered;
            }
            break;
        }
    }
    c->r[3] = app;
    c->lr = lr;
    return recovered;
}

bool nodeCallback(u32 callback) {
    if (!callback || !read32(callback)) return true;
    const auto vt = read32(read32(callback));
    return read32(vt + 0xc) == 0x8071a97c && read32(vt + 0x10) == 0x8071a9c0;
}

// Preserve the virtual clock on the direct matrix path. Input and
// interrupts are timestamped using the number of taken loop back-edges.
void account(gc_ctx* c, unsigned edges) {
    while (edges--) {
        if (GC_UNLIKELY(++gc_steps >= gc_step_deadline || c->attn)) gc_safepoint(c);
    }
}
} // namespace

extern "C" void wrap_BrawlQuota(gc_ctx* c, gc_func run) {
    if (!enabled && !audit::active) return run(c);
    const u32 app = c->r[3], fields = c->r[4], caller = c->lr;
    run(c);
    batch = caller == 0x800172e8 ? schedule(app, read32(app + 0xfc), gcrt::read16(app + 0xf8), fields) : Batch{};
}

extern "C" void wrap_BrawlStep(gc_ctx* c, gc_func run) {
    if (!enabled && !audit::active) return run(c);
    ++stepSerial;
    const u32 app = c->r[3], i = c->r[4];
    if (app != batch.app || batch.index != i || read32(app + 0xfc) != batch.residue) batch = {};
    intermediate = i + 1 < batch.count && canContinue(app);
    if (audit::active && !gcrt::virtual_time) audit::active = false;
    if (audit::active) audit::beginStep();
    run(c);
    if (audit::active) audit::endStep(c, app, i, batch.count, intermediate);
    intermediate = false;
    if (++batch.index >= batch.count || c->r[3]) batch = {};
}

extern "C" void wrap_BrawlDraw(gc_ctx* c, gc_func run) {
    batch = {};
    const auto before = audit::active ? gcbe_calls : 0;
    const unsigned recovered = outstanding ? finishPending(c) : 0;
    const auto extra = audit::active ? gcbe_calls - before : 0;
    run(c);
    if (audit::active) audit::endPicture(recovered, extra);
}

extern "C" void wrap_BrawlGround(gc_ctx* c, gc_func run) {
    const u32 ground = c->r[3];
    const bool late = c->lr == 0x809751d0;
    if (audit::active && late) audit::groundClock(ground);
    u32 model = 0;
    if (enabled && (read8(ground + 0x6d) & 8) && !(read8(ground + 0x6c) & 2)) {
        // 8096a5fc advances the clocks and clears the completion flag.
        // Only fold the final pose after 8096ab88. Always honour early
        // requests, including those issued by stage-specific logic.
        supersede(ground);
        if (late) model = eligibleModel(ground);
        u32 edges = 0;
        if (model && intermediate && outstanding < 32 && canContinue(batch.app) &&
            canFoldPose(model, stepSerial, edges)) {
            pending[outstanding++] = {ground, read32(ground + 0x28), model};
            if (edges) account(c, edges);
            write8(ground + 0x6c, read8(ground + 0x6c) | 2);
            if (audit::active) ++audit::skipped;
            return;
        }
    }
    if (model) {
        const auto start = gc_steps, deadline = gc_step_deadline;
        run(c);
        // An interrupt invalidates the measurement, not the evaluation.
        rememberPose(model, stepSerial, gc_steps < deadline ? gc_steps - start : 0);
    } else {
        run(c);
    }
    if (audit::active && late && !intermediate) audit::groundPose(ground);
}

// 80047284 chooses between a locked-cache copy and the model's regular
// matrix buffer. On this backend the copy is another round trip through
// host RAM. Use the same direct path as a partial traversal for ordinary
// full poses. The direct path clears bit 0, so require it to be clear.
extern "C" void wrap_BrawlPose(gc_ctx* c, gc_func run) {
    if (!enabled && !audit::active) return run(c);
    const u32 model = c->r[3];
    if (audit::active) ++(c->r[10] ? audit::full : audit::partial);
    unsigned stores = 0;
    if (enabled && c->lr == 0x807143b0 && c->r[8] && !c->r[9] && c->r[10] == 1 &&
        !(read32(model + 0x104) & 1) && nodeCallback(model + 0x11c) &&
        (!read32(model + 0xd4) || !(gcrt::read16(model + 0xda) & 1))) {
        const auto resource = read32(model + 0xe8);
        const auto count = read32(resource + 0x40 + read32(resource + 0x64));
        if (count > 8 && count < 342) {
            if (gcrt::virtual_time && read8(0x8049ed70)) {
                // 801d770c flushes cache lines, 801d7a10 and 801d7ab0
                // split each transfer into chunks of at most 128 lines.
                const u32 bytes = 48 * count;
                const u32 lines = (bytes + (read32(model + 0xec) & 31) + 31) / 32;
                stores = (bytes + 4095) / 4096;
                account(c, lines - 1 + stores);
            }
            c->r[8] = 0;
            if (audit::active) ++audit::direct;
        }
    }
    run(c);
    if (stores) account(c, stores);
}

extern "C" void wrap_BrawlScheduler(gc_ctx* c, gc_func run) {
    if (enabled) processTasks(c);
    else run(c);
}
