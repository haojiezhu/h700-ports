#include "gcrt/runtime.hpp"

namespace {
using u32 = std::uint32_t;
using gcrt::read8;
using gcrt::read16;
using gcrt::read32;
using gcrt::write8;
using gcrt::write16;
using gcrt::write32;

// Preserve the translated loop's interrupt points, including deterministic
// back-edge accounting when the guest clock is virtual.
inline void poll(gc_ctx* c) {
    const bool due = gcrt::virtual_time && ++gc_steps >= gc_step_deadline;
    if (GC_UNLIKELY(due || c->attn)) gc_safepoint(c);
}

// Priority changes are queued during callbacks. Look the task up again by
// ID, as a callback may also have removed it or replaced it in the meantime.
void changePriorities(gc_ctx* c, u32 scheduler) {
    const u32 count = read16(scheduler + 0x140);
    for (u32 i = 0; i < count; ++i) {
        poll(c);
        const u32 entry = scheduler + 0x144 + 12 * i;
        const u32 id = read32(entry + 4);
        const int group = std::int8_t(read8(entry + 9));
        u32 task = read32(scheduler + 0x58 + 4 * group);
        while (task) {
            poll(c);
            if (read32(task + 0x28) == id) break;
            task = read32(task + 0x10);
        }
        if (!task) continue;
        if (!(read8(task + 0x2c) & 1)) {
            write8(read32(entry) + 0x30, read8(entry + 8));
            continue;
        }
        c->r[3] = scheduler;
        c->r[4] = task;
        c->lr = 0x8002e720;
        gc_call(c, 0x8002eb88);
        const u32 priority = read8(entry + 8);
        write8(task + 0x30, priority);
        const u32 head = scheduler + 0x14 + 4 * priority;
        u32 last = read32(head);
        if (!last) {
            write32(head, task);
            continue;
        }
        while (u32 next = read32(last + 8)) {
            poll(c);
            last = next;
        }
        write32(last + 8, task);
        write32(task + 4, last);
    }
    if (count) write16(scheduler + 0x140, 0);
}

void dispatch(gc_ctx* c, u32 scheduler, u32 phase, bool running) {
    const u32 block = read32((phase < 8 ? 0x80422ee8 : 0x80422ec8) + 4 * (phase & 7));
    const u32 slot = (phase < 8 ? 8 : 0x28) + (block - (phase < 8 ? 0x8002dc9c : 0x8002dd40)) / 4;
    for (u32 priority = 0; priority < 17; ++priority) {
        if (priority) poll(c);
        const u32 head = scheduler + 0x14 + priority * 4;
        u32 task = read32(head);
        write16(scheduler + 6, priority);
        while (task) {
            poll(c);
            const auto prev = read32(task + 4);
            write32(scheduler + 12, task);
            write32(scheduler + 16, read32(task + 8));
            const auto flags = read8(task + 0x2c);
            if ((flags & 0x40) && !(flags & (running ? 0x20 : 2))) {
                const auto target = read32(read32(task + 0x3c) + slot);
                const auto delta = target - 0x8002ddc8;
                if (delta <= 0xf0 && !(delta & 15)) {
                    // Each base implementation clears its own phase bit.
                    const auto bit = 1u << (delta / 16);
                    const auto mask = read16(task + 0x32);
                    if (mask & bit) write16(task + 0x32, mask & ~bit);
                } else {
                    c->r[3] = task;
                    c->r[4] = phase < 8 ? phase : block;
                    if (phase < 8) c->r[5] = block;
                    c->lr = running ? 0x8002e618 : 0x8002e640;
                    c->ctr = target;
                    gc_call(c, target);
                }
            }
            // The scheduler exposes the cursor to unlinkProcessList.
            if (read8(task + 0x2c) & 1) task = read32(task + 8);
            else task = prev ? read32(scheduler + 16) : read32(head);
        }
    }
}
} // namespace

void processTasks(gc_ctx* c) {
    const auto scheduler = c->r[3], stack = c->r[1], lr = c->lr;
    const bool running = c->r[4] != 0;
    c->r[1] -= 0x30;
    write32(c->r[1], stack);
    write32(stack + 4, lr);
    for (unsigned i = 24; i < 32; ++i) write32(stack - 4 * (32 - i), c->r[i]);
    c->lr = 0x8002e598;
    gc_call(c, 0x8002e44c);
    write8(scheduler, 1);
    for (u32 phase = 0; phase < 16; ++phase) {
        if (phase) poll(c);
        write8(scheduler + 1, phase);
        // 8002e5c4 tests the shifted 1 itself, which is nonzero for all
        // sixteen phases. The preceding branch enables the whole pass.
        if (!read32(scheduler + 8)) dispatch(c, scheduler, phase, running);
    }
    write32(scheduler + 12, 0);
    write32(scheduler + 16, 0);
    changePriorities(c, scheduler);
    write8(scheduler, 0);
    c->r[1] = stack;
    c->lr = lr;
}
