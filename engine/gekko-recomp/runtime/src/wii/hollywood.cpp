// Hollywood's registers as Broadway sees them at 0xCD000000: the IPC mailbox to IOS, the
// interrupt flags and mask for Broadway, the Starlet timer and the GPIOs. Layout and the IPC
// handshake follow WiiBrew's Hardware/IPC and Hardware/Hollywood Registers pages.
//
// A request: the PPC writes its physical address to PPCMSG and sets X1. IOS acknowledges
// with Y2 and, when the request is done, writes the reply into it and passes its address in
// ARMMSG with Y1. Y1 and Y2 interrupt Broadway when IY1 and IY2 allow it (IRQ 30, PI cause
// bit 14). The PPC clears Y1 or Y2 by writing 1 to them and sets X2 after it read a reply.
#include "wii/hollywood.hpp"

#include "gcrt/runtime.hpp"
#include "starlet/ios/ios.hpp"

#include <deque>

namespace gcrt::hollywood {
namespace {

constexpr std::uint32_t X1 = 1, Y2 = 2, Y1 = 4, X2 = 8, IY1 = 0x10, IY2 = 0x20;
constexpr std::uint32_t kIrqIpc = 1u << 30;
constexpr std::uint64_t kReplyGapNs = 2000;

struct Hollywood final : Device {
    std::uint32_t ppc_msg = 0, ctrl = 0, arm_msg = 0;
    std::uint32_t irq_flags = 0, irq_mask = 0;
    std::uint32_t regs[0x2000] = {};   // the rest, as written
    std::deque<std::uint32_t> replies;
    EventId send_event = 0;
    unsigned unknown_reported = 0;

    const char* name() const override { return "Hollywood"; }

    std::uint32_t irq() override { return (irq_flags & irq_mask) ? PI_HOLLYWOOD : 0; }

    void update() {
        if (((ctrl & Y1) && (ctrl & IY1)) || ((ctrl & Y2) && (ctrl & IY2))) irq_flags |= kIrqIpc;
        interrupts_changed();
    }

    // One reply at a time: the PPC must have taken the previous one and its acknowledgement.
    void try_send() {
        if (replies.empty() || (ctrl & (Y1 | Y2)) || (irq_flags & kIrqIpc)) return;
        arm_msg = replies.front();
        replies.pop_front();
        starlet::ios::write_reply(arm_msg);
        ctrl |= Y1;
        update();
    }
    void schedule_send(std::uint64_t delay) {
        if (send_event || replies.empty()) return;
        send_event = schedule_in(delay, [this] {
            send_event = 0;
            try_send();
        });
    }

    std::uint32_t read32(std::uint32_t o) override {
        switch (o) {
        case 0x000: return ppc_msg;
        case 0x004: return ctrl;
        case 0x008: return arm_msg;
        case 0x00C: return 0;
        case 0x010: note_time_poll(); return static_cast<std::uint32_t>(now_ns() * 243 / 128000);   // 1.898 MHz
        case 0x030: return irq_flags;
        case 0x034: return irq_mask;
        case 0x0C8: return regs[o / 4];   // GPIO inputs: buttons released, I2C acknowledged
        case 0x5A0: return 0xCAFE0011u;    // LT_CHIPREVID
        default:
            if (o >= sizeof regs) return 0;
            return regs[o / 4];
        }
    }
    std::uint32_t read16(std::uint32_t o) override {
        const std::uint32_t w = read32(o & ~3u);
        return (o & 2) ? (w & 0xFFFF) : (w >> 16);
    }
    void write32(std::uint32_t o, std::uint32_t v) override { store(o, v, ~0u); }
    // Only the written half changes, so a 1 in the other half clears nothing.
    void write16(std::uint32_t o, std::uint32_t v) override {
        const bool low = o & 2;
        store(o & ~3u, low ? (v & 0xFFFF) : (v << 16), low ? 0xFFFFu : 0xFFFF0000u);
    }

    // A write of the bits in mask; v is zero outside them.
    void store(std::uint32_t o, std::uint32_t v, std::uint32_t mask) {
        const auto merge = [&](std::uint32_t old) { return (old & ~mask) | v; };
        switch (o) {
        case 0x000: ppc_msg = merge(ppc_msg); break;
        case 0x004:
            ctrl = (ctrl & ~(mask & (IY1 | IY2))) | (v & (IY1 | IY2));
            ctrl &= ~(v & (Y1 | Y2));
            if (v & X1) {
                const std::uint32_t request = ppc_msg;
                ctrl |= Y2;   // acknowledged before IOS looks at it
                update();
                starlet::ios::submit(request);
            }
            if (v & X2) schedule_send(kReplyGapNs);
            update();
            if (!(ctrl & (Y1 | Y2))) schedule_send(kReplyGapNs);
            break;
        case 0x030:   // the IPC flag is a level: it comes back while Y1 or Y2 is still pending
            irq_flags &= ~v;
            update();
            schedule_send(kReplyGapNs);
            break;
        case 0x034: irq_mask = merge(irq_mask); interrupts_changed(); break;
        default:
            if (o < sizeof regs) regs[o / 4] = merge(regs[o / 4]);
            if (verbosity > 1 && unknown_reported++ < 64) log("Hollywood: write %03x = %08x/%08x\n", o, v, mask);
            break;
        }
    }
};

Hollywood device;

} // namespace

void init() { register_hollywood(&device); }

void reply(std::uint32_t request) {
    device.replies.push_back(request);
    device.schedule_send(kReplyGapNs);
}

} // namespace gcrt::hollywood
