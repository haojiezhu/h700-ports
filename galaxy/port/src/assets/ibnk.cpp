#include "assets/ibnk.hpp"
#include <algorithm>
#include <cmath>

namespace galaxy::assets {
namespace {
constexpr std::size_t record_budget = 65536;
struct Decoder {
    ByteView bytes, envelopes;
    std::size_t records = 0;
    void count(std::size_t n) {
        if (n > record_budget - records)
            throw AssetError("IBNK metadata exceeds record budget");
        records += n;
    }
    float scalar(std::size_t at) {
        auto v = bytes.be_float(at);
        if (!std::isfinite(v))
            throw AssetError("non-finite IBNK scalar");
        return v;
    }
    std::size_t pointer(std::size_t at, std::size_t minimum) {
        auto off = bytes.be32(at);
        if (!off)
            throw AssetError("null IBNK metadata pointer");
        bytes.check(off, minimum);
        return off;
    }
    std::vector<EnvelopePoint> points(std::size_t at) {
        if (at & 1)
            throw AssetError("unaligned IBNK envelope offset");
        std::vector<EnvelopePoint> result;
        for (;; at += 6) {
            count(1);
            auto signed16 = [](std::uint16_t n) {
                return static_cast<std::int16_t>(n <= 32767 ? int(n) : int(n) - 65536);
            };
            auto cmd = signed16(envelopes.be16(at));
            if (cmd < 0 || cmd > 15)
                throw AssetError("invalid IBNK envelope command");
            result.push_back({cmd, signed16(envelopes.be16(at + 2)), signed16(envelopes.be16(at + 4))});
            if (cmd > 10)
                return result;
        }
    }
    BankEffect effect(std::size_t at) {
        bytes.check(at, 16);
        const auto tag = bytes.be32(at);
        const auto target = bytes.u8(at + 4);
        if (target > 4)
            throw AssetError("unsupported IBNK effect target");
        if (tag == 0x52616e64)
            return {true, target, 0, 0, scalar(at + 8), scalar(at + 12)};
        if (tag == 0x53656e73) {
            auto sense = bytes.u8(at + 5), pivot = bytes.u8(at + 6);
            if (sense > 2 || pivot > 127)
                throw AssetError("invalid IBNK sense effect");
            return {false, target, sense, pivot, scalar(at + 8), scalar(at + 12)};
        }
        throw AssetError("unsupported IBNK effect kind");
    }
    std::vector<BankEffect> effects(std::size_t &at) {
        auto n = bytes.be32(at);
        at += 4;
        if (n > 64)
            throw AssetError("IBNK effect count exceeds native budget");
        count(n);
        bytes.check(at, std::size_t(n) * 4);
        std::vector<BankEffect> result;
        result.reserve(n);
        for (unsigned i = 0; i < n; ++i, at += 4)
            result.push_back(effect(pointer(at, 16)));
        return result;
    }
    std::vector<BankVelocity> velocities(std::size_t &at) {
        auto n = bytes.be32(at);
        at += 4;
        if (n > 128)
            throw AssetError("IBNK velocity count exceeds MIDI range");
        count(n);
        bytes.check(at, std::size_t(n) * 16);
        std::vector<BankVelocity> result;
        result.reserve(n);
        for (unsigned i = 0; i < n; ++i, at += 16)
            result.push_back({bytes.u8(at), static_cast<std::uint16_t>(bytes.be32(at + 4) & 65535),
                              scalar(at + 8), scalar(at + 12)});
        return result;
    }
    BankInstrument instrument(std::size_t at, std::size_t oscillator_count) {
        BankInstrument result;
        auto tag = bytes.be32(at);
        at += 4;
        if (tag == 0x496e7374) {
            auto n = bytes.be32(at);
            at += 4;
            if (n > 2)
                throw AssetError("IBNK instrument exceeds primary oscillator slots");
            bytes.check(at, std::size_t(n) * 4);
            for (unsigned i = 0; i < n; ++i, at += 4) {
                auto index = bytes.be32(at);
                if (index >= oscillator_count)
                    throw AssetError("IBNK oscillator index outside table");
                result.oscillators.push_back(index);
            }
            result.effects = effects(at);
            auto keys = bytes.be32(at);
            at += 4;
            if (keys > 128)
                throw AssetError("IBNK key count exceeds MIDI range");
            count(keys);
            result.keys.reserve(keys);
            for (unsigned i = 0; i < keys; ++i) {
                auto high = bytes.u8(at);
                at += 4;
                auto velocity = velocities(at);
                result.keys.push_back({high, std::move(velocity)});
            }
            result.volume = scalar(at);
            result.pitch = scalar(at + 4);
        } else if (tag == 0x50657263) {
            result.percussion = true;
            auto n = bytes.be32(at);
            at += 4;
            if (n > 128)
                throw AssetError("IBNK percussion count exceeds primary slots");
            count(n);
            bytes.check(at, std::size_t(n) * 4);
            for (unsigned i = 0; i < n; ++i) {
                auto entry = bytes.be32(at + 4 * i);
                if (!entry)
                    continue;
                bytes.check(entry, 16);
                BankPercussion drum;
                drum.volume = scalar(entry + 4);
                drum.pitch = scalar(entry + 8);
                drum.pan = float(bytes.u8(entry + 12)) / 127;
                drum.release = bytes.be16(entry + 14);
                auto cursor = std::size_t(entry) + 16;
                drum.effects = effects(cursor);
                drum.velocities = velocities(cursor);
                result.drums[i] = std::move(drum);
            }
        } else
            throw AssetError("unsupported IBNK instrument kind");
        return result;
    }
};
} // namespace
InstrumentBankMetadata read_ibnk(ByteView bytes) {
    if (bytes.size() > 32 * 1024 * 1024)
        throw AssetError("IBNK source exceeds native resource budget");
    bytes.check(0, 32);
    if (bytes.be32(0) != 0x49424e4b || bytes.be32(12) != 1)
        throw AssetError("native instrument parser requires IBNK v1");
    auto size = bytes.be32(4);
    if (size < 32)
        throw AssetError("short IBNK resource");
    bytes.check(0, size);
    std::size_t extent = size;
    ByteView env, osc, list;
    bool has_env = false, has_osc = false, has_list = false;
    for (std::size_t at = 32; at < size;) {
        if (size - at < 8) {
            for (auto p = at; p < size; ++p)
                if (bytes.u8(p))
                    throw AssetError("nonzero IBNK trailing padding");
            break;
        }
        bytes.check(at, 8);
        auto tag = bytes.be32(at), n = bytes.be32(at + 4);
        auto chunk = bytes.subview(at + 8, n);
        extent = std::max(extent, at + 8 + std::size_t(n));
        if (tag == 0x454e5654) {
            if (has_env)
                throw AssetError("duplicate IBNK ENVT chunk");
            env = chunk;
            has_env = true;
        } else if (tag == 0x4f534354) {
            if (has_osc)
                throw AssetError("duplicate IBNK OSCT chunk");
            osc = chunk;
            has_osc = true;
        } else if (tag == 0x4c495354) {
            if (has_list)
                throw AssetError("duplicate IBNK LIST chunk");
            list = chunk;
            has_list = true;
        }
        // Petari limits chunk starts by mSize; original final LIST payloads can extend it.
        at = (at + 8 + std::size_t(n) + 3) & ~std::size_t(3);
    }
    if (!has_env || !has_osc || !has_list)
        throw AssetError("missing IBNK metadata chunk");
    bytes = bytes.subview(0, extent);
    InstrumentBankMetadata result;
    result.number = bytes.be32(8);
    if (result.number > 255)
        throw AssetError("IBNK bank number exceeds primary default bank table");
    Decoder reader{bytes, env};
    auto oscillators = osc.be32(0);
    reader.count(oscillators);
    osc.check(4, std::size_t(oscillators) * 28);
    result.oscillators.reserve(oscillators);
    for (unsigned i = 0; i < oscillators; ++i) {
        auto at = std::size_t(4) + i * 28;
        auto base = std::size_t(osc.data() - bytes.data()) + at;
        if (osc.u8(at + 4) > 6)
            throw AssetError("invalid IBNK oscillator target");
        result.oscillators.push_back({osc.u8(at + 4), reader.scalar(base + 8), reader.scalar(base + 20),
                                      reader.scalar(base + 24), reader.points(osc.be32(at + 12)),
                                      reader.points(osc.be32(at + 16))});
    }
    auto programs = list.be32(0);
    if (programs > 240)
        throw AssetError("IBNK programs exceed primary bank slots");
    reader.count(programs);
    list.check(4, std::size_t(programs) * 4);
    result.programs.resize(programs);
    for (unsigned i = 0; i < programs; ++i) {
        auto at = list.be32(4 + 4 * i);
        if (at)
            result.programs[i] = reader.instrument(at, result.oscillators.size());
    }
    return result;
}
} // namespace galaxy::assets
