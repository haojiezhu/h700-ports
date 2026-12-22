// /dev/usb/oh1/57e/305: the Wii's Bluetooth controller and its paired Wii Remotes. HCI
// carries addresses in the opposite order to SYSCONF. After WiiBrew's /dev/usb/oh1 and
// Wiimote pages and the Bluetooth core specification (HCI, L2CAP).
#include "kernel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace starlet::ios {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kHostAddress[6] = {0x4D, 0x52, 0x1B, 0x9B, 0x19, 0x00};   // wire order
constexpr std::uint16_t kFirstHandle = 0x0100;
constexpr std::uint16_t kAclMtu = 339, kAclPackets = 10;
constexpr std::uint64_t kScanNs = 1000000000, kPowerOffNs = 3000000000;
constexpr std::uint16_t kPsmSdp = 0x0001, kPsmControl = 0x0011, kPsmInterrupt = 0x0013;
constexpr std::uint64_t kReportNs = 5000000;   // 200 reports per second
constexpr std::size_t kMaxQueued = 256;         // packets nobody read yet; the oldest go first

void le16(Bytes& b, std::uint16_t v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
std::uint16_t get_le16(const std::uint8_t* p) { return p[0] | (p[1] << 8); }
void append(Bytes& b, const std::uint8_t* p, std::size_t n) { b.insert(b.end(), p, p + n); }

struct Channel {
    std::uint16_t psm = 0, local = 0, remote = 0;
    bool connected = false, we_configured = false, they_configured = false;
    bool open() const { return connected && we_configured && they_configured; }
};

class Bluetooth;

class WiiRemote {
public:
    WiiRemote(Bluetooth& controller, int slot)
        : index(slot), handle(kFirstHandle + slot), address(remote_address(slot)), controller_(controller) {
        std::reverse(address.begin(), address.end());
    }

    const int index;
    const std::uint16_t handle;
    std::array<std::uint8_t, 6> address;
    enum State { Idle, Requested, Connected } state = Idle;
    std::uint8_t role = 0;

    void connect() {
        state = Connected;
        next_cid_ = 0x0040;
        next_ident_ = 1;
        // A Wii Remote reconnecting opens its HID channels itself.
        schedule_in(200000000, [this, run = link_run_] {
            if (run == link_run_ && !control_.local) open_channel(control_, kPsmControl);
        });
        schedule_tick();
    }
    void disconnect(std::uint8_t reason);

    void receive(std::uint16_t cid, const std::uint8_t* data, std::uint32_t size) {
        if (cid == 0x0001) signal(data, size);
        else if (cid == control_.local && control_.open()) hid_control(data, size);
        else if (cid == interrupt_.local && interrupt_.open()) hid_interrupt(data, size);
        else if (cid == sdp_.local) log("IOS: bluetooth: SDP request ignored\n");
    }

private:
    Bluetooth& controller_;
    Channel control_, interrupt_, sdp_;
    std::uint16_t next_cid_ = 0;
    std::uint8_t next_ident_ = 0;
    bool reporting_ = false;
    std::uint32_t link_run_ = 0, tick_run_ = 0;
    std::uint64_t missing_ns_ = 0;

    std::uint8_t mode_ = 0x30, leds_ = 0;
    bool continuous_ = false, ir_ = false, speaker_ = false, mute_ = false;
    std::uint16_t last_buttons_ = 0xFFFF;
    std::uint32_t shake_phase_ = 0;
    int tilt_ = 0;
    std::array<std::uint8_t, 0x1700> eeprom_ = initial_eeprom();
    std::array<std::uint8_t, 0x100> speaker_regs_ = {}, ir_regs_ = {};

    static std::array<std::uint8_t, 0x1700> initial_eeprom() {
        std::array<std::uint8_t, 0x1700> e = {};
        // Accelerometer calibration, twice: zero g, packed low bits, one g, low bits, motor and
        // volume, checksum (sum + 0x55).
        const std::uint8_t cal[9] = {0x80, 0x80, 0x80, 0x00, 0x9A, 0x9A, 0x9A, 0x00, 0x40};
        for (std::uint32_t base : {0x16u, 0x20u}) {
            std::uint8_t sum = 0x55;
            for (int i = 0; i < 9; ++i) sum += e[base + i] = cal[i];
            e[base + 9] = sum;
        }
        return e;
    }

    // ACL and L2CAP.
    void send_l2cap(std::uint16_t cid, const Bytes& payload);
    void send_signal(std::uint8_t code, std::uint8_t ident, const Bytes& data) {
        Bytes s = {code, ident};
        le16(s, static_cast<std::uint16_t>(data.size()));
        s.insert(s.end(), data.begin(), data.end());
        send_l2cap(0x0001, s);
    }
    Channel* by_local(std::uint16_t cid) {
        for (Channel* c : {&control_, &interrupt_, &sdp_})
            if (c->local && c->local == cid) return c;
        return nullptr;
    }
    Channel* by_psm(std::uint16_t psm) {
        return psm == kPsmControl ? &control_ : psm == kPsmInterrupt ? &interrupt_ : psm == kPsmSdp ? &sdp_ : nullptr;
    }

    void open_channel(Channel& c, std::uint16_t psm) {
        c = {};
        c.psm = psm;
        c.local = next_cid_++;
        Bytes d;
        le16(d, psm);
        le16(d, c.local);
        send_signal(0x02, next_ident_++, d);
    }
    void configure(Channel& c) {
        Bytes d;
        le16(d, c.remote);
        le16(d, 0);
        const std::uint8_t mtu[4] = {0x01, 0x02, 0xB9, 0x00};   // MTU 185
        append(d, mtu, 4);
        send_signal(0x04, next_ident_++, d);
    }
    void channel_progress() {
        if (control_.open() && !interrupt_.local) open_channel(interrupt_, kPsmInterrupt);
        if (control_.open() && interrupt_.open() && !reporting_) {
            last_buttons_ = 0xFFFF;
            set_reporting(true);
        }
    }

    // The fixed part of each request and response read below.
    static std::uint16_t signal_size(std::uint8_t code) {
        switch (code) {
        case 0x02: case 0x06: return 4;
        case 0x03: case 0x05: return 6;
        case 0x04: return 2;
        default: return 0;
        }
    }
    void signal(const std::uint8_t* p, std::uint32_t n) {
        while (n >= 4) {
            const std::uint8_t code = p[0], ident = p[1];
            if (config().trace_bluetooth) log("BT: L2CAP signal %02x\n", code);
            const std::uint16_t length = get_le16(p + 2);
            const std::uint8_t* d = p + 4;
            if (length > n - 4) break;
            if (length < signal_size(code)) {
                Bytes r;
                le16(r, 0);   // command not understood
                send_signal(0x01, ident, r);
                p += 4 + length;
                n -= 4 + length;
                continue;
            }
            switch (code) {
            case 0x02: {   // Connection Request
                const std::uint16_t psm = get_le16(d), source = get_le16(d + 2);
                Channel* c = by_psm(psm);
                Bytes r;
                if (!c) {
                    le16(r, 0);
                    le16(r, source);
                    le16(r, 2);   // PSM not supported
                    le16(r, 0);
                    send_signal(0x03, ident, r);
                    break;
                }
                *c = {};
                c->psm = psm;
                c->local = next_cid_++;
                c->remote = source;
                c->connected = true;
                le16(r, c->local);
                le16(r, source);
                le16(r, 0);
                le16(r, 0);
                send_signal(0x03, ident, r);
                configure(*c);
                break;
            }
            case 0x03: {   // Connection Response
                const std::uint16_t dest = get_le16(d), source = get_le16(d + 2), result = get_le16(d + 4);
                Channel* c = by_local(source);
                if (c && result == 0) {
                    c->remote = dest;
                    c->connected = true;
                    configure(*c);
                } else if (c && result != 1) {
                    log("IOS: bluetooth: the stack refused channel %04x (result %u)\n", c->psm, result);
                }
                break;
            }
            case 0x04: {   // Configuration Request
                const std::uint16_t dest = get_le16(d);
                Channel* c = by_local(dest);
                Bytes r;
                le16(r, c ? c->remote : 0);
                le16(r, 0);
                le16(r, c ? 0 : 2);
                send_signal(0x05, ident, r);
                if (c) {
                    c->they_configured = true;
                    channel_progress();
                }
                break;
            }
            case 0x05: {   // Configuration Response
                const std::uint16_t source = get_le16(d), result = get_le16(d + 4);
                if (Channel* c = by_local(source); c && result == 0) {
                    c->we_configured = true;
                    channel_progress();
                }
                break;
            }
            case 0x06: {   // Disconnection Request
                const std::uint16_t dest = get_le16(d), source = get_le16(d + 2);
                Bytes r;
                le16(r, dest);
                le16(r, source);
                send_signal(0x07, ident, r);
                if (Channel* c = by_local(dest)) *c = {};
                if (!interrupt_.open()) set_reporting(false);
                break;
            }
            case 0x07:     // Disconnection Response
            case 0x01:     // Command Reject
                break;
            default: {
                Bytes r;
                le16(r, 0);   // command not understood
                send_signal(0x01, ident, r);
                break;
            }
            }
            p += 4 + length;
            n -= 4 + length;
        }
    }

    // HID.
    void hid_control(const std::uint8_t* p, std::uint32_t n) {
        if (!n) return;
        if ((p[0] & 0xF0) == 0x50) {   // SET_REPORT
            send_l2cap(control_.remote, {0x00});
            if (n > 1) output_report(p + 1, n - 1);
        }
    }
    void hid_interrupt(const std::uint8_t* p, std::uint32_t n) {
        if (n > 1 && p[0] == 0xA2) output_report(p + 1, n - 1);
    }

    void input_report(const Bytes& r) {
        if (!interrupt_.open()) return;
        Bytes b = {0xA1};
        b.insert(b.end(), r.begin(), r.end());
        send_l2cap(interrupt_.remote, b);
    }
    static Bytes with_buttons(std::uint8_t id, std::uint16_t buttons) {
        return {id, static_cast<std::uint8_t>(buttons >> 8), static_cast<std::uint8_t>(buttons)};
    }
    Bytes with_buttons(std::uint8_t id) const {
        const Remote r = host().remote(index);
        return with_buttons(id, r.connected ? r.buttons : 0);
    }
    void ack(std::uint8_t report, std::uint8_t error = 0) {
        Bytes r = with_buttons(0x22);
        r.push_back(report);
        r.push_back(error);
        input_report(r);
    }
    void status_report() {
        Bytes r = with_buttons(0x20);
        r.push_back(static_cast<std::uint8_t>((leds_ << 4) | (ir_ ? 0x08 : 0) | (speaker_ ? 0x04 : 0)));
        r.push_back(0);
        r.push_back(0);
        r.push_back(0xC0);   // battery
        input_report(r);
    }

    void output_report(const std::uint8_t* p, std::uint32_t n) {
        const std::uint8_t id = p[0];
        const std::uint8_t* d = p + 1;
        if (config().trace_bluetooth) log("BT: output report %02x\n", id);
        const std::uint32_t size = n - 1;
        if (!size && id != 0x15) return;
        const bool wants_ack = size && (d[0] & 0x02);
        switch (id) {
        case 0x10: break;   // rumble
        case 0x11: leds_ = d[0] >> 4; if (wants_ack) ack(id); break;
        case 0x12:
            if (size >= 2) {
                continuous_ = d[0] & 0x04;
                mode_ = d[1];
                last_buttons_ = 0xFFFF;
            }
            if (wants_ack) ack(id);
            break;
        case 0x13: case 0x1A: ir_ = d[0] & 0x04; if (wants_ack) ack(id); break;
        case 0x14: speaker_ = d[0] & 0x04; if (wants_ack) ack(id); break;
        case 0x19: mute_ = d[0] & 0x04; if (wants_ack) ack(id); break;
        case 0x15: status_report(); break;
        case 0x16: if (size >= 21) write_memory(d); break;
        case 0x17: if (size >= 6) read_memory(d); break;
        case 0x18: break;   // speaker data
        default: log("IOS: Wii Remote output report %02x\n", id); break;
        }
    }

    std::uint8_t* registers(std::uint32_t address) {
        switch (address >> 16) {
        case 0xA2: return &speaker_regs_[address & 0xFF];
        case 0xB0: return &ir_regs_[address & 0xFF];
        default: return nullptr;   // 0xA4: no extension
        }
    }
    void write_memory(const std::uint8_t* d) {
        const bool regs = d[0] & 0x04;
        const std::uint32_t address = (d[1] << 16) | (d[2] << 8) | d[3];
        const std::uint32_t size = std::min<std::uint32_t>(d[4], 16);
        std::uint8_t error = 0;
        for (std::uint32_t i = 0; i < size; ++i) {
            if (regs) {
                if (std::uint8_t* r = registers(address + i)) *r = d[5 + i];
                else error = 7;
            } else if (address + i < eeprom_.size()) {
                eeprom_[address + i] = d[5 + i];
            } else {
                error = 8;
            }
        }
        ack(0x16, error);
    }
    void read_memory(const std::uint8_t* d) {
        const bool regs = d[0] & 0x04;
        const std::uint32_t address = (d[1] << 16) | (d[2] << 8) | d[3];
        std::uint32_t size = (d[4] << 8) | d[5];
        std::uint32_t offset = 0;
        do {
            const std::uint32_t chunk = std::min<std::uint32_t>(size - offset, 16);
            std::uint8_t error = 0, data[16] = {};
            for (std::uint32_t i = 0; i < chunk; ++i) {
                const std::uint32_t a = address + offset + i;
                if (regs) {
                    if (std::uint8_t* r = registers(a)) data[i] = *r;
                    else error = 7;
                } else if (a < eeprom_.size()) {
                    data[i] = eeprom_[a];
                } else {
                    error = 8;
                }
            }
            Bytes r = with_buttons(0x21);
            r.push_back(static_cast<std::uint8_t>(((chunk ? chunk - 1 : 0) << 4) | error));
            const std::uint32_t low = (address + offset) & 0xFFFF;
            r.push_back(static_cast<std::uint8_t>(low >> 8));
            r.push_back(static_cast<std::uint8_t>(low));
            append(r, data, 16);
            input_report(r);
            if (error) break;
            offset += chunk;
        } while (offset < size);
    }

    // Ten-bit acceleration. A sideways remote tilts around X. Keep the length
    // of gravity at the calibrated 104 counts per g. Full tilt is about 60 degrees.
    void acceleration(std::uint16_t a[3], bool shaking) {
        const int y = tilt_ * 90 / 100;
        a[0] = 0x200;
        a[1] = static_cast<std::uint16_t>(0x200 + y);
        a[2] = static_cast<std::uint16_t>(0x200 + std::lround(std::sqrt(104 * 104 - y * y)));
        if (shaking) {
            const bool phase = (shake_phase_++ / 3) & 1;
            a[0] = phase ? 0x3FF : 0x000;
            a[1] = phase ? 0x000 : 0x3FF;
            a[2] = phase ? 0x3FF : 0x100;
        } else {
            shake_phase_ = 0;
        }
    }

    void set_reporting(bool on) {
        if (reporting_ == on) return;
        reporting_ = on;
        ++tick_run_;
        schedule_tick();
    }

    // A link can lose power even before the stack has opened both HID channels.
    std::uint64_t tick_interval() const { return reporting_ ? kReportNs : 100000000; }
    void schedule_tick() {
        schedule_in(tick_interval(), [this, run = tick_run_] {
            if (run == tick_run_) tick();
        });
    }
    void tick() {
        const Remote r = host().remote(index);
        if (r.connected) {
            missing_ns_ = 0;
        } else {
            missing_ns_ += tick_interval();
            if (missing_ns_ >= kPowerOffNs) {
                disconnect(0x15);   // remote powered off
                return;
            }
        }
        schedule_tick();
        if (!reporting_) return;
        const std::uint16_t buttons = r.connected ? r.buttons : 0;
        const bool shaking = r.connected && r.shaking;
        const int tilt = r.connected ? std::clamp(r.tilt, -100, 100) : 0;
        if (!continuous_ && buttons == last_buttons_ && !shaking && !shake_phase_ && tilt == tilt_) return;
        // Spread changes across reports so a reversal does not look like a shake.
        tilt_ += std::clamp(tilt - tilt_, -10, 10);
        last_buttons_ = buttons;
        data_report(buttons, shaking);
    }

    void data_report(std::uint16_t buttons, bool shaking) {
        Bytes r = with_buttons(mode_, buttons);
        std::uint16_t a[3];
        acceleration(a, shaking);
        const bool accel = mode_ == 0x31 || mode_ == 0x33 || mode_ == 0x35 || mode_ == 0x37 || mode_ == 0x3E || mode_ == 0x3F;
        if (accel) {
            r[1] |= static_cast<std::uint8_t>((a[0] & 3) << 5);
            r[2] |= static_cast<std::uint8_t>(((a[1] >> 1) & 1) << 5 | ((a[2] >> 1) & 1) << 6);
            r.push_back(static_cast<std::uint8_t>(a[0] >> 2));
            r.push_back(static_cast<std::uint8_t>(a[1] >> 2));
            r.push_back(static_cast<std::uint8_t>(a[2] >> 2));
        }
        std::size_t ir = 0, ext = 0;
        switch (mode_) {
        case 0x30: case 0x31: break;
        case 0x32: ext = 8; break;
        case 0x33: ir = 12; break;
        case 0x34: ext = 19; break;
        case 0x35: ext = 16; break;
        case 0x36: ir = 10; ext = 9; break;
        case 0x37: ir = 10; ext = 6; break;
        case 0x3D: r.erase(r.begin() + 1, r.end()); ext = 21; break;
        default:
            log("IOS: Wii Remote report mode %02x\n", mode_);
            mode_ = 0x30;
            return;
        }
        r.insert(r.end(), ir, 0xFF);   // no pointer
        r.insert(r.end(), ext, 0x00);
        input_report(r);
    }
};

class Bluetooth {
public:
    void send_acl(Bytes b) { enqueue(acl_, std::move(b)); }

    void disconnected(std::uint16_t handle, std::uint8_t reason) {
        // A new connection can reuse the handle before the stack reads the last reports.
        acl_.erase(std::remove_if(acl_.begin(), acl_.end(), [handle](const Bytes& b) {
            return (get_le16(b.data()) & 0x0FFF) == handle;
        }), acl_.end());
        Bytes e = handle_event(handle);
        e.push_back(reason);
        event(0x05, e);
    }

    Result control(const Request& r) {
        if (r.in.size() < 6 || r.io.empty()) return done(kEInval);
        const std::uint8_t* p = bytes(r.io[0].address, r.io[0].size);
        if (!p || r.io[0].size < 3) return done(kEInval);
        command(get_le16(p), p + 3, std::min<std::uint32_t>(p[2], r.io[0].size - 3));
        return done(static_cast<std::int32_t>(r.io[0].size));
    }

    Result transfer(const Request& r) {
        if (r.in.empty() || r.io.empty()) return done(kEInval);
        const std::uint8_t* ep = bytes(r.in[0].address, 1);
        if (!ep) return done(kEInval);
        switch (*ep) {
        case 0x81:
            if (config().trace_bluetooth) log("BT: event read posted (%zu queued)\n", events_.size());
            event_reads_.push_back(r);
            pump();
            return later();
        case 0x82: acl_reads_.push_back(r); pump(); return later();
        case 0x02: {
            const std::uint8_t* p = bytes(r.io[0].address, r.io[0].size);
            if (!p) return done(kEInval);
            acl_out(p, r.io[0].size);
            return done(static_cast<std::int32_t>(r.io[0].size));
        }
        default:
            log("IOS: bluetooth endpoint %02x\n", *ep);
            return done(kEInval);
        }
    }

    void close() {
        for (auto* reads : {&event_reads_, &acl_reads_}) {
            for (const Request& r : *reads) complete(r, kEInval);
            reads->clear();
        }
    }

private:
    std::deque<Bytes> events_, acl_;
    std::deque<Request> event_reads_, acl_reads_;
    bool page_scan_ = false, scan_pending_ = false;
    std::uint32_t dropped_ = 0;
    std::array<WiiRemote, kRemoteCount> remotes_ = {{{*this, 0}, {*this, 1}, {*this, 2}, {*this, 3}}};

    // HCI.
    void deliver(std::deque<Bytes>& queue, std::deque<Request>& reads) {
        while (!queue.empty() && !reads.empty()) {
            const Request r = reads.front();
            reads.pop_front();
            Bytes& b = queue.front();
            const std::uint32_t n = std::min<std::uint32_t>(b.size(), r.io[0].size);
            if (n < b.size()) log("IOS: bluetooth packet of %zu bytes cut to %u\n", b.size(), n);
            if (config().trace_bluetooth) log("BT: delivered %02x (%u bytes)\n", b[0], n);
            write_guest(r.io[0].address, b.data(), n);
            queue.pop_front();
            complete(r, static_cast<std::int32_t>(n));
        }
    }
    void pump() {
        deliver(events_, event_reads_);
        deliver(acl_, acl_reads_);
    }
    void enqueue(std::deque<Bytes>& queue, Bytes b) {
        if (queue.size() == kMaxQueued) {
            if (!dropped_++) log("IOS: bluetooth: nobody reads; dropping the oldest packets\n");
            queue.pop_front();
        }
        queue.push_back(std::move(b));
        pump();
    }

    void event(std::uint8_t code, const Bytes& params) {
        if (config().trace_bluetooth) log("BT: event %02x\n", code);
        Bytes b = {code, static_cast<std::uint8_t>(params.size())};
        b.insert(b.end(), params.begin(), params.end());
        enqueue(events_, std::move(b));
    }
    void command_complete(std::uint16_t opcode, Bytes ret) {
        Bytes p = {1};
        le16(p, opcode);
        p.insert(p.end(), ret.begin(), ret.end());
        event(0x0E, p);
    }
    void command_status(std::uint16_t opcode, std::uint8_t status = 0) {
        Bytes p = {status, 1};
        le16(p, opcode);
        event(0x0F, p);
    }
    static Bytes handle_event(std::uint16_t handle, std::uint8_t status = 0) {
        Bytes p = {status};
        le16(p, handle);
        return p;
    }
    static Bytes address_event(const std::uint8_t* address, std::uint8_t status = 0) {
        Bytes p = {status};
        append(p, address, 6);
        return p;
    }

    WiiRemote* by_address(const std::uint8_t* p, std::uint32_t n) {
        if (n < 6) return nullptr;
        for (auto& r : remotes_)
            if (std::equal(r.address.begin(), r.address.end(), p)) return &r;
        return nullptr;
    }
    WiiRemote* by_handle(std::uint16_t handle) {
        const unsigned index = handle - kFirstHandle;
        if (index >= remotes_.size() || remotes_[index].state != WiiRemote::Connected) return nullptr;
        return &remotes_[index];
    }

    void schedule_scan() {
        if (!page_scan_ || scan_pending_) return;
        scan_pending_ = true;
        schedule_in(kScanNs, [this] {
            scan_pending_ = false;
            if (!page_scan_) return;
            for (auto& r : remotes_) {
                if (r.state != WiiRemote::Idle || !host().remote(r.index).connected) continue;
                r.state = WiiRemote::Requested;
                Bytes e(r.address.begin(), r.address.end());
                e.insert(e.end(), {0x00, 0x04, 0x48, 1});   // device class, ACL
                event(0x04, e);
            }
            schedule_scan();
        });
    }

    void role_change(WiiRemote& r, std::uint8_t role) {
        r.role = role;
        Bytes e = address_event(r.address.data());
        e.push_back(role);
        event(0x12, e);
    }
    void connection_complete(WiiRemote& r, std::uint8_t status) {
        Bytes e = handle_event(r.handle, status);
        append(e, r.address.data(), 6);
        e.push_back(1);
        e.push_back(0);
        event(0x03, e);
    }

    void command(std::uint16_t opcode, const std::uint8_t* p, std::uint32_t n) {
        if (config().trace_bluetooth) {
            std::string text;
            char hex[4];
            for (std::uint32_t i = 0; i < n && i < 24; ++i) text += (std::snprintf(hex, sizeof hex, " %02x", p[i]), hex);
            log("BT: command %04x:%s\n", opcode, text.c_str());
        }
        switch (opcode) {
        case 0x1001:   // Read_Local_Version_Information: Bluetooth 2.0, Broadcom
            command_complete(opcode, {0, 0x03, 0xA7, 0x40, 0x03, 0x0F, 0x00, 0x8F, 0x40});
            break;
        case 0x1003:   // Read_Local_Supported_Features
            command_complete(opcode, {0, 0xFF, 0xFF, 0x8D, 0xFE, 0x9B, 0xF9, 0x00, 0x80});
            break;
        case 0x1005: {   // Read_Buffer_Size
            Bytes r = {0};
            le16(r, kAclMtu);
            r.push_back(64);
            le16(r, kAclPackets);
            le16(r, 0);
            command_complete(opcode, r);
            break;
        }
        case 0x1009:   // Read_BD_ADDR
            command_complete(opcode, address_event(kHostAddress));
            break;
        case 0x0C14: {   // Read_Local_Name
            Bytes r = {0};
            Bytes name(248, 0);
            std::memcpy(name.data(), "Wii", 3);
            r.insert(r.end(), name.begin(), name.end());
            command_complete(opcode, r);
            break;
        }
        case 0x0C0D: {   // Read_Stored_Link_Key
            const bool all = n >= 7 && p[6];
            const WiiRemote* requested = by_address(p, n);
            Bytes keys = {0};
            for (const auto& r : remotes_) {
                if (!all && &r != requested) continue;
                ++keys[0];
                append(keys, r.address.data(), 6);
                keys.insert(keys.end(), 16, 0);
            }
            if (keys[0]) event(0x15, keys);   // Return_Link_Keys
            command_complete(opcode, {0, 0xFF, 0x00, keys[0], 0});
            break;
        }
        case 0x0C12:   // Delete_Stored_Link_Key
            command_complete(opcode, {0, 0, 0});
            break;
        case 0x0C11:   // Write_Stored_Link_Key
            command_complete(opcode, {0, n ? p[0] : std::uint8_t(0)});
            break;
        case 0x0C19:   // Read_Scan_Enable
            command_complete(opcode, {0, static_cast<std::uint8_t>(page_scan_ ? 2 : 0)});
            break;
        case 0x0C1A:   // Write_Scan_Enable
            page_scan_ = n && (p[0] & 2);
            command_complete(opcode, {0});
            schedule_scan();
            break;
        case 0x0409:   // Accept_Connection_Request
        case 0x040A: {   // Reject_Connection_Request
            WiiRemote* r = by_address(p, n);
            if (!r || r->state != WiiRemote::Requested) {
                command_status(opcode, 0x02);   // unknown connection
                break;
            }
            command_status(opcode);
            if (opcode == 0x040A) {
                r->state = WiiRemote::Idle;
                connection_complete(*r, 0x0F);
                break;
            }
            if (n >= 7 && p[6] == 0) role_change(*r, 0);
            else r->role = 1;
            connection_complete(*r, 0);
            r->connect();
            break;
        }
        case 0x040B:   // Link_Key_Request_Reply
        case 0x040C:   // Link_Key_Request_Negative_Reply
        case 0x040D:   // PIN_Code_Request_Reply
        case 0x040E: {   // PIN_Code_Request_Negative_Reply
            WiiRemote* r = by_address(p, n);
            if (n < 6) command_complete(opcode, {0x12});
            else command_complete(opcode, address_event(p, r ? 0 : 0x02));
            if (r && opcode == 0x040B) event(0x06, handle_event(r->handle));
            break;
        }
        case 0x0419: {   // Remote_Name_Request
            WiiRemote* r = by_address(p, n);
            command_status(opcode, r ? 0 : 0x02);
            if (r) {
                Bytes e = address_event(p);
                e.resize(7 + 248);
                std::memcpy(e.data() + 7, kRemoteName, sizeof kRemoteName);
                event(0x07, e);
            }
            break;
        }
        case 0x080B: {   // Switch_Role
            WiiRemote* r = by_address(p, n);
            if (!r || r->state != WiiRemote::Connected || n < 7) {
                command_status(opcode, 0x02);
                break;
            }
            command_status(opcode);
            role_change(*r, p[6]);
            break;
        }
        case 0x0809:   // Role_Discovery
        case 0x080D:   // Write_Link_Policy_Settings
        case 0x0C28:   // Write_Automatic_Flush_Timeout
        case 0x0C37: {   // Write_Link_Supervision_Timeout
            const std::uint16_t handle = n >= 2 ? get_le16(p) : 0;
            WiiRemote* r = by_handle(handle);
            Bytes e = handle_event(handle, r ? 0 : 0x02);
            if (opcode == 0x0809) e.push_back(r ? r->role : 0);
            command_complete(opcode, e);
            break;
        }
        case 0x0406: case 0x040F: case 0x0411: case 0x0413: case 0x041B:
        case 0x041D: case 0x041F: case 0x0803: case 0x0804:
            link_command(opcode, p, n);
            break;
        case 0x0401:   // Inquiry: no new devices around
            command_status(opcode);
            schedule_in(1000000000, [this] { event(0x01, {0}); });
            break;
        case 0x0C03:   // Reset
        case 0x0C0A:   // Write_PIN_Type
        case 0x0C13:   // Write_Local_Name
        case 0x0C18:   // Write_Page_Timeout
        case 0x0C24:   // Write_Class_Of_Device
        case 0x0C33:   // Host_Buffer_Size
        case 0x0C43:   // Write_Inquiry_Scan_Type
        case 0x0C45:   // Write_Inquiry_Mode
        case 0x0C47:   // Write_Page_Scan_Type
        case 0xFC4C:   // Broadcom vendor commands the Wii's stack sends at start-up
        case 0xFC4F:
            command_complete(opcode, {0});
            break;
        default:
            log("IOS: bluetooth HCI command %04x unknown\n", opcode);
            command_complete(opcode, {0x01});   // Unknown HCI Command
            break;
        }
    }

    void link_command(std::uint16_t opcode, const std::uint8_t* p, std::uint32_t n) {
        WiiRemote* r = n >= 2 ? by_handle(get_le16(p)) : nullptr;
        command_status(opcode, r ? 0 : 0x02);
        if (!r) return;
        Bytes e = handle_event(r->handle);
        switch (opcode) {
        case 0x0406:   // Disconnect
            r->disconnect(n >= 3 ? p[2] : 0x16);
            break;
        case 0x040F:   // Change_Connection_Packet_Type
            e.push_back(n >= 4 ? p[2] : 0x18);
            e.push_back(n >= 4 ? p[3] : 0xCC);
            event(0x1D, e);
            break;
        case 0x0411:   // Authentication_Requested
            event(0x17, Bytes(r->address.begin(), r->address.end()));
            break;
        case 0x0413:   // Set_Connection_Encryption
            e.push_back(n >= 3 ? p[2] : 0);
            event(0x08, e);
            break;
        case 0x041B: {   // Read_Remote_Supported_Features
            const std::uint8_t features[8] = {0xBC, 0x02, 0x04, 0x38, 0x08, 0x00, 0x00, 0x00};
            append(e, features, 8);
            event(0x0B, e);
            break;
        }
        case 0x041D:   // Read_Remote_Version_Information
            e.push_back(0x02);
            le16(e, 0x000F);
            le16(e, 0x0229);
            event(0x0C, e);
            break;
        case 0x041F:   // Read_Clock_Offset
            le16(e, 0x3818);
            event(0x1C, e);
            break;
        case 0x0803:   // Sniff_Mode
            e.push_back(2);
            le16(e, n >= 4 ? get_le16(p + 2) : 0x0008);
            event(0x14, e);
            break;
        case 0x0804:   // Exit_Sniff_Mode
            e.push_back(0);
            le16(e, 0);
            event(0x14, e);
            break;
        }
    }

    void acl_out(const std::uint8_t* p, std::uint32_t n) {
        if (n < 4) return;
        const std::uint16_t header = get_le16(p), length = get_le16(p + 2);
        WiiRemote* r = by_handle(header & 0x0FFF);
        if (!r) return;
        if (((header >> 12) & 3) == 1) log("IOS: bluetooth: fragmented ACL packet dropped\n");
        else if (n >= 8u && length >= 4) {
            const std::uint16_t l2_length = get_le16(p + 4), cid = get_le16(p + 6);
            const std::uint8_t* data = p + 8;
            const std::uint32_t size = std::min<std::uint32_t>(l2_length, n - 8);
            r->receive(cid, data, size);
        }
        Bytes e = {1};
        le16(e, r->handle);
        le16(e, 1);
        event(0x13, e);   // Number_Of_Completed_Packets
    }
};

void WiiRemote::disconnect(std::uint8_t reason) {
    state = Idle;
    ++link_run_;
    ++tick_run_;
    missing_ns_ = 0;
    control_ = interrupt_ = sdp_ = {};
    reporting_ = continuous_ = ir_ = speaker_ = mute_ = false;
    mode_ = 0x30;
    leds_ = 0;
    shake_phase_ = 0;
    tilt_ = 0;
    speaker_regs_.fill(0);
    ir_regs_.fill(0);
    controller_.disconnected(handle, reason);
}

void WiiRemote::send_l2cap(std::uint16_t cid, const Bytes& payload) {
    Bytes b;
    le16(b, handle | 0x2000);
    le16(b, static_cast<std::uint16_t>(payload.size() + 4));
    le16(b, static_cast<std::uint16_t>(payload.size()));
    le16(b, cid);
    b.insert(b.end(), payload.begin(), payload.end());
    controller_.send_acl(std::move(b));
}

std::optional<Bluetooth> bluetooth;

class BluetoothHandle final : public Handle {
public:
    Result ioctlv(const Request& r) override {
        switch (r.arg[0]) {
        case 0: return bluetooth->control(r);
        case 1: case 2: return bluetooth->transfer(r);
        default:
            log("IOS: bluetooth ioctlv %x\n", r.arg[0]);
            return done(kEInval);
        }
    }
    void close() override { bluetooth->close(); }
};

struct BluetoothService final : Service {
    std::unique_ptr<Handle> open(const std::string&, std::uint32_t, std::int32_t&) override {
        return std::make_unique<BluetoothHandle>();
    }
} bluetooth_service;

} // namespace

void add_bluetooth() {
    bluetooth.emplace();
    add_service("/dev/usb/oh1/57e/305", &bluetooth_service);
}

} // namespace starlet::ios
