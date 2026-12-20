#include "starlet/gx/decoder.hpp"

#if defined(STARLET_GX_TRACE)
#include "trace/recorder.hpp"
#define STARLET_GX_TRACE_DECODER(...) ::starlet::gx::trace::DecoderCall starlet_trace_call(tap_.get(), *this, __VA_ARGS__)
#define STARLET_GX_TRACE_DECODER_RESULT(value) starlet_trace_call.result(value)
#else
#define STARLET_GX_TRACE_DECODER(...) ((void)0)
#define STARLET_GX_TRACE_DECODER_RESULT(value) ((void)0)
#endif

#include <stdexcept>

#include <algorithm>
#include <cstring>
#include <limits>
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#include <arm_neon.h>
#endif

namespace starlet::gx {
namespace {
inline std::uint16_t be16(const std::uint8_t* p) {
    std::uint16_t v;
    std::memcpy(&v, p, 2);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return __builtin_bswap16(v);
#else
    return v;
#endif
}
inline std::uint32_t be32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
}
// 0x00, 0x10 and 0x20 select and clear the performance counters (GXSetVCacheMetric,
// GXClearVCacheMetric, GXSetGPMetric): stored, no effect on drawing.
bool supported_cp(std::uint8_t address) {
    return address == 0x00 || address == 0x10 || address == 0x20 || address == 0x30 || address == 0x40 ||
           address == 0x50 || address == 0x60 ||
           (address >= 0x70 && address <= 0x97 && (address & 15) < 8) ||
           (address >= 0xa0 && address <= 0xbf);
}
bool triangles(std::uint8_t opcode) {
    switch (opcode & 0xf8) {
    case 0x80: case 0x90: case 0x98: case 0xa0: return true;
    default: return false;
    }
}
bool primitive(std::uint8_t opcode) {
    switch (opcode & 0xf8) {
    case 0x80: case 0x90: case 0x98: case 0xa0: case 0xa8: case 0xb0: case 0xb8: return true;
    default: return false;
    }
}
inline std::size_t scan_nops(const std::uint8_t* p, std::size_t remaining) {
    std::size_t run = 1;
    while (run + 8 <= remaining) {
        std::uint64_t w;
        std::memcpy(&w, p + run, 8);
        if (w != 0) break;
        run += 8;
    }
    while (run < remaining && p[run] == 0) ++run;
    return run;
}
inline std::uint64_t hash_list_key(std::uint64_t key, std::uint32_t size, bool by_address) {
    std::uint64_t h = key ^ (std::uint64_t{size} << 32) ^ (by_address ? 0x9e3779b97f4a7c15ull : 0ull);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    return h ^ (h >> 33);
}
} // namespace

struct Decoder::ListCache {
    static constexpr std::size_t state_sets = 128, state_ways = 2;
    static constexpr std::size_t shape_sets = 128, shape_ways = 2;
    static constexpr std::size_t min_list_bytes = 16;
    static constexpr std::size_t max_state_list_bytes = 8192;
    static constexpr std::size_t max_shape_list_bytes = 65536;
    static constexpr std::size_t max_arena_words = 65536; // 256 KB cap before resetting arenas.

    enum class StepKind : std::uint8_t { bp, cp, xf };
    struct Step {
        StepKind kind;
        std::uint8_t count;
        std::uint16_t xf_addr;
        std::uint32_t offset;
    };
    struct CpOp { std::uint8_t address; std::uint32_t value; };

    struct StateEntry {
        bool valid = false;
        bool by_address = false;
        bool bp_only = false;
        std::uint32_t size = 0;
        std::uint64_t key = 0;
        const void* source_key = nullptr;
        std::uint64_t source_gen = 0;
        std::uint64_t validated_epoch = 0;
        std::uint64_t last_used = 0;
        std::uint32_t total_commands = 0;
        std::uint32_t fast_bp = 0, fast_cp = 0, fast_xf = 0, nops = 0;
        std::uint32_t step_off = 0, step_count = 0;
        std::uint32_t bp_off = 0, bp_count = 0;
    };

    struct ShapeOp {
        enum class Kind : std::uint8_t { indexed_xf, draw };
        Kind kind;
        std::uint8_t opcode;
        std::uint8_t vat;
        std::uint8_t matrix_bytes;
        std::uint16_t vertex_count;
        std::uint16_t run_count;
        std::uint32_t nops_before;
        std::uint32_t xf_word;
        std::uint32_t vertices_offset;
        std::uint32_t vertices_size;
        std::uint32_t run_first;
        std::uint32_t total_vertices;
    };

    struct ShapeEntry {
        bool valid = false;
        bool by_address = false;
        std::uint32_t size = 0;
        std::uint64_t key = 0;
        const void* source_key = nullptr;
        std::uint64_t source_gen = 0;
        std::uint64_t validated_epoch = 0;
        std::uint64_t last_used = 0;
        std::uint64_t layout_rev = ~std::uint64_t{0};
        std::uint32_t trailing_nops = 0;
        std::uint32_t op_off = 0, op_count = 0;
    };

    std::array<std::array<StateEntry, state_ways>, state_sets> state_entries{};
    std::array<std::array<ShapeEntry, shape_ways>, shape_sets> shape_entries{};
    std::uint64_t clock = 0;
    std::uint64_t reader, last_epoch;
    ListCache(std::uint64_t domain, std::uint64_t epoch) : reader(domain), last_epoch(epoch) {}

    // Flat arenas: zero per-entry heap allocations and O(1) destruction.
    std::vector<Step> step_arena;
    std::vector<std::uint32_t> bp_arena;
    std::vector<CpOp> cp_arena;
    std::vector<std::uint32_t> xf_arena;
    std::vector<ShapeOp> shape_op_arena;
    std::vector<PrimitiveRun> shape_run_arena;

    static void destroy(ListCache* p) noexcept { delete p; }

    void clear_state() {
        for (auto& set : state_entries) for (auto& e : set) e.valid = false;
        step_arena.clear();
        bp_arena.clear();
        cp_arena.clear();
        xf_arena.clear();
    }

    void clear_shape() {
        for (auto& set : shape_entries) for (auto& e : set) e.valid = false;
        shape_op_arena.clear();
        shape_run_arena.clear();
    }

    void clear() {
        clear_state();
        clear_shape();
        clock = 0;
    }

    StateEntry* find_state(std::uint64_t key, std::uint32_t size, bool by_address) {
        auto& set = state_entries[hash_list_key(key, size, by_address) & (state_sets - 1)];
        for (auto& e : set) {
            if (e.valid && e.key == key && e.size == size && e.by_address == by_address) return &e;
        }
        return nullptr;
    }

    ShapeEntry* find_shape(std::uint64_t key, std::uint32_t size, bool by_address) {
        auto& set = shape_entries[hash_list_key(key, size, by_address) & (shape_sets - 1)];
        for (auto& e : set) {
            if (e.valid && e.key == key && e.size == size && e.by_address == by_address) return &e;
        }
        return nullptr;
    }

    StateEntry* try_compile_state(const Decoder& d, ByteView bytes, std::uint64_t key, bool by_address,
                                  MemoryReader::SourceIdentity id, std::uint64_t epoch) {
        if (!id.generation || bytes.size < min_list_bytes || bytes.size > max_state_list_bytes) return nullptr;
        if (bp_arena.size() + xf_arena.size() + cp_arena.size() > max_arena_words) clear_state();
        const std::size_t step_mark = step_arena.size();
        const std::size_t bp_mark = bp_arena.size();
        const std::size_t cp_mark = cp_arena.size();
        const std::size_t xf_mark = xf_arena.size();
        auto rollback = [&]() -> StateEntry* {
            step_arena.resize(step_mark);
            bp_arena.resize(bp_mark);
            cp_arena.resize(cp_mark);
            xf_arena.resize(xf_mark);
            return nullptr;
        };
        const auto* p = bytes.data;
        const std::size_t n = bytes.size;
        std::size_t pos = 0;
        std::uint32_t total_cmds = 0, f_bp = 0, f_cp = 0, f_xf = 0, nops = 0;
        while (pos < n) {
            const std::uint8_t op = p[pos];
            const std::size_t rem = n - pos;
            if (op == 0x61) {
                if (rem < 5) return rollback();
                const std::uint8_t flags = d.bp_flags_[p[pos + 1]];
                if (flags & Decoder::bp_plain_silent_bit) {
                    const std::uint32_t word = be32(p + pos + 1);
                    if (step_arena.size() > step_mark && step_arena.back().kind == StepKind::bp &&
                        step_arena.back().count < 255) {
                        ++step_arena.back().count;
                    } else {
                        step_arena.push_back({StepKind::bp, 1, 0, static_cast<std::uint32_t>(bp_arena.size())});
                    }
                    bp_arena.push_back(word);
                    ++f_bp;
                    ++total_cmds;
                    pos += 5;
                    continue;
                }
                if (flags & Decoder::bp_dropped_bit) {
                    ++f_bp;
                    ++total_cmds;
                    pos += 5;
                    continue;
                }
                return rollback();
            }
            if (op == 0x00) {
                if (!d.fast_nop_) return rollback();
                const std::size_t run = scan_nops(p + pos, rem);
                nops += static_cast<std::uint32_t>(run);
                total_cmds += static_cast<std::uint32_t>(run);
                pos += run;
                continue;
            }
            if (op == 0x10) {
                if (!d.fast_xf_ || rem < 5 || p[pos + 1] != 0 || p[pos + 2] >= 16) return rollback();
                const std::size_t count = std::size_t{p[pos + 2]} + 1;
                const std::size_t size = 5 + count * 4;
                const std::uint16_t addr = be16(p + pos + 3);
                if (rem < size || addr + count > State::xf_words) return rollback();
                const auto off = static_cast<std::uint32_t>(xf_arena.size());
                for (std::size_t i = 0; i < count; ++i) xf_arena.push_back(be32(p + pos + 5 + i * 4));
                step_arena.push_back({StepKind::xf, static_cast<std::uint8_t>(count), addr, off});
                ++f_xf;
                ++total_cmds;
                pos += size;
                continue;
            }
            if (op == 0x08) {
                if (rem < 6 || !d.cp_flags_[p[pos + 1]]) return rollback();
                const std::uint8_t addr = p[pos + 1];
                const std::uint32_t val = be32(p + pos + 2);
                if (step_arena.size() > step_mark && step_arena.back().kind == StepKind::cp &&
                    step_arena.back().count < 255) {
                    ++step_arena.back().count;
                } else {
                    step_arena.push_back({StepKind::cp, 1, 0, static_cast<std::uint32_t>(cp_arena.size())});
                }
                cp_arena.push_back({addr, val});
                ++f_cp;
                ++total_cmds;
                pos += 6;
                continue;
            }
            return rollback();
        }
        const bool bp_only = (f_cp == 0 && f_xf == 0);
        if (bp_only) step_arena.resize(step_mark);
        auto& set = state_entries[hash_list_key(key, static_cast<std::uint32_t>(n), by_address) & (state_sets - 1)];
        StateEntry* slot = &set[0];
        for (auto& e : set) {
            if (!e.valid || (e.key == key && e.size == n && e.by_address == by_address)) { slot = &e; break; }
            if (e.last_used < slot->last_used) slot = &e;
        }
        slot->valid = true;
        slot->by_address = by_address;
        slot->bp_only = bp_only;
        slot->size = static_cast<std::uint32_t>(n);
        slot->key = key;
        slot->source_key = id.key;
        slot->source_gen = id.generation;
        slot->validated_epoch = epoch;
        slot->last_used = ++clock;
        slot->total_commands = total_cmds;
        slot->fast_bp = f_bp;
        slot->fast_cp = f_cp;
        slot->fast_xf = f_xf;
        slot->nops = nops;
        slot->step_off = static_cast<std::uint32_t>(step_mark);
        slot->step_count = static_cast<std::uint32_t>(step_arena.size() - step_mark);
        slot->bp_off = static_cast<std::uint32_t>(bp_mark);
        slot->bp_count = static_cast<std::uint32_t>(bp_arena.size() - bp_mark);
        return slot;
    }

    void apply_state(Decoder& d, const StateEntry& e, Decoder::Budget& budget) const {
        budget.commands += e.total_commands;
        d.counts_.fast_bp += e.fast_bp;
        d.counts_.fast_cp += e.fast_cp;
        d.counts_.fast_xf += e.fast_xf;
        d.counts_.nops += e.nops;
        auto* const bp = d.state_.bp_.data();
        const auto* const bp_words = bp_arena.data();
        const auto apply_bp_run = [&](std::uint32_t begin, std::uint32_t end) {
            std::uint64_t rev_d = 0, bp_state_d = 0;
            for (std::uint32_t i = begin; i < end; ++i) {
                const std::uint32_t word = bp_words[i];
                const unsigned a = word >> 24;
                const std::uint32_t value = word & 0xffffffu;
                const std::uint32_t old_bp = bp[a];
                if (old_bp != value) {
                    bp[a] = value;
                    const bool tev = (a & 0xf8u) == 0xe0u;
                    if (tev) {
                        const unsigned bank = (value >> 23) & 1u;
                        const std::uint32_t reg_val = value & 0x7fffffu;
                        auto& slot = d.state_.tev_registers_[bank][a - 0xe0u];
                        if (slot != reg_val) {
                            slot = reg_val;
                            if (bank) ++d.state_.tev_other_revision_;
                            else ++d.state_.tev_color_revision_;
                        }
                    }
                    d.state_.mark_bp(static_cast<std::uint8_t>(a));
                    ++rev_d;
                    if (!tev || (value & 0x800000u)) ++bp_state_d;
                    d.state_.bump_bp_categories(static_cast<std::uint8_t>(a), old_bp, value);
                }
            }
            if (rev_d) {
                d.state_.revision_ += rev_d;
                d.state_.bp_revision_ += rev_d;
                d.state_.bp_state_revision_ += bp_state_d;
            }
        };
        if (e.bp_only) {
            apply_bp_run(e.bp_off, e.bp_off + e.bp_count);
            return;
        }
        auto* const cp = d.state_.cp_.data();
        const auto* const cp_ops = cp_arena.data();
        const auto* const xf_words = xf_arena.data();
        const std::uint32_t send = e.step_off + e.step_count;
        for (std::uint32_t si = e.step_off; si < send; ++si) {
            const auto& step = step_arena[si];
            if (step.kind == StepKind::bp) {
                apply_bp_run(step.offset, step.offset + step.count);
            } else if (step.kind == StepKind::xf) {
                d.apply_xf_host(step.xf_addr, xf_words + step.offset, step.count);
            } else {
                std::uint64_t rev_d = 0, layout_d = 0;
                const std::uint32_t end = step.offset + step.count;
                for (std::uint32_t i = step.offset; i < end; ++i) {
                    const auto& op = cp_ops[i];
                    if (cp[op.address] != op.value) {
                        cp[op.address] = op.value;
                        ++rev_d;
                        if (op.address < 0xa0) ++layout_d;
                    }
                }
                if (rev_d) {
                    d.state_.revision_ += rev_d;
                    d.state_.cp_revision_ += rev_d;
                    d.state_.cp_layout_revision_ += layout_d;
                }
            }
        }
    }

    ShapeEntry* try_compile_shape(Decoder& d, ByteView bytes, std::uint64_t key, bool by_address,
                                  MemoryReader::SourceIdentity id, std::uint64_t epoch) {
        if (!id.generation || bytes.size < min_list_bytes || bytes.size > max_shape_list_bytes) return nullptr;
        if (shape_op_arena.size() > 16384 || shape_run_arena.size() > 32768) clear_shape();
        const std::size_t op_mark = shape_op_arena.size();
        const std::size_t run_mark = shape_run_arena.size();
        auto rollback = [&]() -> ShapeEntry* {
            shape_op_arena.resize(op_mark);
            shape_run_arena.resize(run_mark);
            return nullptr;
        };
        const auto* p = bytes.data;
        const std::size_t n = bytes.size;
        std::size_t pos = 0;
        std::uint32_t pending_nops = 0;
        while (pos < n) {
            const std::uint8_t opcode = p[pos];
            const std::size_t rem = n - pos;
            if (d.limits_.host_opcodes.test(opcode)) return rollback();
            if (opcode == 0x00) {
                if (!d.fast_nop_) return rollback();
                const std::size_t run = scan_nops(p + pos, rem);
                pending_nops += static_cast<std::uint32_t>(run);
                pos += run;
                continue;
            }
            if (opcode == 0x20 || opcode == 0x28 || opcode == 0x30 || opcode == 0x38) {
                if (rem < 5) return rollback();
                const std::uint32_t word = be32(p + pos + 1);
                const std::uint32_t dst = word & 0xfffu;
                const std::uint32_t count = ((word >> 12) & 15u) + 1u;
                if (dst + count > 0x1000u) return rollback();
                ShapeOp op{};
                op.kind = ShapeOp::Kind::indexed_xf;
                op.opcode = opcode;
                op.nops_before = pending_nops;
                op.xf_word = word;
                pending_nops = 0;
                shape_op_arena.push_back(op);
                pos += 5;
                continue;
            }
            if (primitive(opcode)) {
                if (rem < 3) return rollback();
                const std::uint16_t vcount = be16(p + pos + 1);
                const std::uint8_t vat = opcode & 7u;
                auto& cached = d.layouts_[vat];
                if (cached.revision != d.state_.cp_layout_revision_) {
                    std::string error;
                    if (!d.state_.vertex_layout(vat, cached.layout, error)) {
                        cached.revision = ~std::uint64_t{0};
                        return rollback();
                    }
                    cached.matrix_bytes = static_cast<std::uint8_t>(std::count(
                        cached.layout.matrix_indices.begin(), cached.layout.matrix_indices.end(), true));
                    cached.revision = d.state_.cp_layout_revision_;
                }
                const auto& layout = cached.layout;
                std::size_t consumed = 3 + std::size_t{layout.stride} * vcount;
                if (consumed > d.limits_.max_command_bytes || consumed > rem) return rollback();
                const auto run_first = static_cast<std::uint32_t>(shape_run_arena.size());
                std::uint32_t total = vcount;
                if (d.limits_.merge_primitives && triangles(opcode) && vcount) {
                    while (consumed + 3 <= rem && (shape_run_arena.size() - run_first) < 0xfffe) {
                        const auto next = p[pos + consumed];
                        if (d.limits_.host_opcodes.test(next)) break;
                        const std::uint16_t count = be16(p + pos + consumed + 1);
                        const std::size_t rbytes = 3 + std::size_t{layout.stride} * count;
                        if ((next & 7u) != vat || !triangles(next) || !count || total + count > 0xffffu ||
                            rbytes > rem - consumed || consumed + rbytes > d.limits_.max_command_bytes)
                            break;
                        if (shape_run_arena.size() == run_first) {
                            shape_run_arena.push_back({static_cast<std::uint8_t>(opcode & 0xf8u), vcount, 0});
                        }
                        shape_run_arena.push_back({static_cast<std::uint8_t>(next & 0xf8u), count,
                                                   static_cast<std::uint32_t>(consumed)});
                        total += count;
                        consumed += rbytes;
                    }
                }
                ShapeOp op{};
                op.kind = ShapeOp::Kind::draw;
                op.opcode = static_cast<std::uint8_t>(opcode & 0xf8u);
                op.vat = vat;
                op.matrix_bytes = cached.matrix_bytes;
                op.vertex_count = vcount;
                op.run_count = static_cast<std::uint16_t>(shape_run_arena.size() - run_first);
                op.nops_before = pending_nops;
                op.vertices_offset = static_cast<std::uint32_t>(pos + 3);
                op.vertices_size = static_cast<std::uint32_t>(consumed - 3);
                op.run_first = run_first;
                op.total_vertices = total;
                pending_nops = 0;
                shape_op_arena.push_back(op);
                pos += consumed;
                continue;
            }
            return rollback();
        }
        if (shape_op_arena.size() == op_mark) return rollback();
        auto& set = shape_entries[hash_list_key(key, static_cast<std::uint32_t>(n), by_address) & (shape_sets - 1)];
        ShapeEntry* slot = &set[0];
        for (auto& e : set) {
            if (!e.valid || (e.key == key && e.size == n && e.by_address == by_address)) { slot = &e; break; }
            if (e.last_used < slot->last_used) slot = &e;
        }
        slot->valid = true;
        slot->by_address = by_address;
        slot->size = static_cast<std::uint32_t>(n);
        slot->key = key;
        slot->source_key = id.key;
        slot->source_gen = id.generation;
        slot->validated_epoch = epoch;
        slot->last_used = ++clock;
        slot->layout_rev = d.state_.cp_layout_revision_;
        slot->trailing_nops = pending_nops;
        slot->op_off = static_cast<std::uint32_t>(op_mark);
        slot->op_count = static_cast<std::uint32_t>(shape_op_arena.size() - op_mark);
        return slot;
    }

    bool apply_shape(Decoder& d, const ShapeEntry& e, ByteView bytes, Decoder::Budget& budget) const {
        const auto charge_nops = [&](std::uint32_t nops) -> bool {
            if (!nops) return true;
            const std::size_t avail = d.limits_.max_commands - budget.commands;
            if (nops > avail) {
                budget.commands += avail;
                d.counts_.nops += avail;
                return d.fail(Error::work_limit, "GX command work limit exceeded");
            }
            budget.commands += nops;
            d.counts_.nops += nops;
            return true;
        };
        const std::uint32_t oend = e.op_off + e.op_count;
        for (std::uint32_t oi = e.op_off; oi < oend; ++oi) {
            const auto& op = shape_op_arena[oi];
            if (!charge_nops(op.nops_before)) return false;
            if (op.kind == ShapeOp::Kind::indexed_xf) {
                if (budget.commands >= d.limits_.max_commands) {
                    return d.fail(Error::work_limit, "GX command work limit exceeded");
                }
                ++budget.commands;
                ++d.counts_.general[op.opcode];
                if (!d.execute_indexed_xf(op.opcode, op.xf_word)) return false;
            } else {
                const std::size_t cmds = op.run_count ? op.run_count : 1;
                if (cmds > d.limits_.max_commands - budget.commands) {
                    return d.fail(Error::work_limit, "GX command work limit exceeded");
                }
                budget.commands += cmds;
                ++d.counts_.general[op.opcode];
                auto& cached = d.layouts_[op.vat];
                if (cached.revision != d.state_.cp_layout_revision_) {
                    std::string error;
                    if (!d.state_.vertex_layout(op.vat, cached.layout, error)) {
                        cached.revision = ~std::uint64_t{0};
                        return d.fail(Error::invalid_vertex_layout, error.c_str());
                    }
                    cached.matrix_bytes = static_cast<std::uint8_t>(std::count(
                        cached.layout.matrix_indices.begin(), cached.layout.matrix_indices.end(), true));
                    cached.revision = d.state_.cp_layout_revision_;
                }
                Draw draw;
                draw.primitive = op.opcode;
                draw.vat = op.vat;
                draw.vertex_count = op.vertex_count;
                draw.layout = cached.layout;
                draw.vertices = {bytes.data + op.vertices_offset, op.vertices_size};
                if (op.run_count) {
                    draw.runs = shape_run_arena.data() + op.run_first;
                    draw.run_count = op.run_count;
                }
                if (!d.sink_.draw(d.state_, draw, d.memory_)) {
                    return d.fail(Error::sink_rejected, "GX sink rejected draw");
                }
                if (!d.status_) return false;
                if (op.matrix_bytes && draw.vertex_count) {
                    d.latch_matrix_indices(draw, op.matrix_bytes, op.total_vertices);
                }
            }
        }
        return charge_nops(e.trailing_nops);
    }
};

Decoder::Decoder(MemoryReader& memory, CommandSink& sink, Limits limits, EfbLayout efb)
#if defined(STARLET_GX_TRACE)
    : tap_(trace::attach(this, memory, sink, limits, efb), trace::detach), state_(efb), memory_(trace::memory(*tap_)),
      sink_(trace::sink(*tap_)), limits_(limits), list_cache_(nullptr, ListCache::destroy) {
#else
    : state_(efb), memory_(memory), sink_(sink), limits_(limits), list_cache_(nullptr, ListCache::destroy) {
#endif
    if (limits_.max_command_bytes < 6 || limits_.max_expanded_bytes < limits_.max_command_bytes ||
        limits_.max_commands == 0 || limits_.max_display_list_depth > 64) {
        fail(Error::invalid_input, "invalid GX decoder limits");
    }
    fast_nop_ = !limits_.host_opcodes.test(0x00);
    fast_xf_ = !limits_.host_opcodes.test(0x10) && limits_.max_command_bytes >= 69;
    const bool stream_bp_ok = !limits_.host_opcodes.test(0x61);
    const bool stream_cp_ok = !limits_.host_opcodes.test(0x08);
    for (unsigned a = 0; a < 256; ++a) {
        const bool notify = sink.observes_bp(static_cast<std::uint8_t>(a));
        // TLUT loads, texture-cache invalidation and the mask need apply_bp.
        const bool special = a == 0x65 || a == 0x66 || a == 0xfe;
        const bool plain = stream_bp_ok && !limits_.filtered_bp.test(a) && !limits_.dropped_bp.test(a) && !special;
        const bool dropped = stream_bp_ok && limits_.dropped_bp.test(a);
        std::uint8_t f = 0;
        if (plain) f |= bp_plain_bit;
        if (dropped) f |= bp_dropped_bit;
        if (notify) f |= bp_notify_bit;
        if (plain && !notify) f |= bp_plain_silent_bit;
        bp_flags_[a] = f;
        cp_flags_[a] = (stream_cp_ok && supported_cp(static_cast<std::uint8_t>(a))) ? 1u : 0u;
    }
}

void Decoder::clear_list_cache() {
    if (list_cache_) list_cache_->clear();
}

std::uint64_t Decoder::list_epoch() {
    const auto epoch = memory_.write_epoch();
    if (list_cache_) {
        // After tracking stops or wraps, a repeated number proves nothing
        // about an older entry. A reassigned reader can also restart at one.
        if (list_cache_->reader != memory_.domain_.id || epoch < list_cache_->last_epoch) list_cache_.reset();
        else list_cache_->last_epoch = epoch;
    }
    return epoch;
}

bool Decoder::fail(Error error, const char* message) {
    if (status_) {
        status_ = {error, message};
    }
    return false;
}

void Decoder::latch_exception() noexcept {
    if (status_) {
        // Allocation failure must not trigger another allocation while unwinding.
        status_.error = Error::processing_exception;
        status_.message.clear();
    }
}

bool Decoder::read_memory(std::uint32_t address, std::uint8_t* destination, std::size_t size) {
    const std::uint64_t end = std::uint64_t{address} + size;
    if (end > (std::uint64_t{1} << 32) || !memory_.copy(address, destination, size)) {
        return fail(Error::memory_read, "GX memory range is unavailable");
    }
    return true;
}

bool Decoder::load_palette(std::uint32_t control) {
    const auto offset = std::size_t{control & 0x3ff} * 512;
    const auto size = std::size_t{(control >> 10) & 0x7ff} * 32;
    if (size > State::palette_bytes - offset || state_.palette_generation_ == std::numeric_limits<std::uint64_t>::max()) {
        return fail(Error::invalid_input, "GX TLUT load exceeds palette memory or generation range");
    }
    std::vector<std::uint8_t> bytes(size);
    if (palette_source_) {
        if (palette_source_->size < size || (size && !palette_source_->data))
            return fail(Error::invalid_input, "host TLUT is smaller than its load");
        std::copy_n(palette_source_->data, size, bytes.data());
    } else if (size && !read_memory((state_.bp_[0x64] & (limits_.wii ? 0xffffffu : 0x1fffffu)) << 5, bytes.data(), size)) {
        return false;
    }
    const auto generation = ++state_.palette_generation_;
    for (std::size_t copied = 0; copied < size;) {
        const auto block_index = (offset + copied) / 512;
        auto block = state_.palette_[block_index] ? std::make_shared<PaletteBlock>(*state_.palette_[block_index])
                                                : std::make_shared<PaletteBlock>();
        const auto count = std::min<std::size_t>(size - copied, 512);
        std::copy_n(bytes.data() + copied, count, block->bytes.data());
        block->valid_chunks |= static_cast<std::uint16_t>((1u << (count / 32)) - 1u);
        block->generation = generation;
        state_.palette_[block_index] = std::move(block);
        copied += count;
    }
    return true;
}

bool Decoder::apply_bp(std::uint32_t word) {
    const auto address = static_cast<std::uint8_t>(word >> 24);
    const auto value = word & 0xffffff;
    // Rewriting an unchanged register leaves the revisions alone; TLUT loads and
    // texture-cache invalidation are operations even when the value repeats.
    bool changed = address == 0x65 || address == 0x66;
    bool color_register = false;
    const auto old_bp = state_.bp_[address];
    if (address == 0xfe) {
        changed |= state_.bp_mask_ != value;
        state_.bp_mask_ = value;
        state_.bp_[address] = value;
    } else {
        const auto merged = (old_bp & ~state_.bp_mask_) | (value & state_.bp_mask_);
        if (address >= 0xe0 && address <= 0xe7 && state_.bp_mask_ != 0xffffff &&
            ((merged ^ old_bp) & 0x800000)) {
            return fail(Error::unsupported_register, "partially masked TEV bank switch is unsupported");
        }
        if (address == 0x65 && !load_palette(merged)) {
            return false;
        }
        changed |= old_bp != merged || state_.bp_mask_ != 0xffffff;
        state_.bp_[address] = merged;
        if (address >= 0xe0 && address <= 0xe7) {
            const unsigned bank = (merged >> 23) & 1;
            const std::uint32_t reg_val = merged & 0x7fffff;
            auto& slot = state_.tev_registers_[bank][address - 0xe0];
            if (slot != reg_val) {
                slot = reg_val;
                if (bank) ++state_.tev_other_revision_;
                else ++state_.tev_color_revision_;
            }
            color_register = !(merged & 0x800000) && state_.bp_mask_ == 0xffffff;
        }
        state_.bp_mask_ = 0xffffff;
        state_.bp_[0xfe] = state_.bp_mask_;
    }
    if (changed) {
        state_.mark_bp(address);
        ++state_.revision_;
        ++state_.bp_revision_;
        if (!color_register) ++state_.bp_state_revision_;
        state_.bump_bp_categories(address, old_bp, state_.bp_[address]);
        if (address == 0x66) ++state_.texture_invalidation_revision_;
    }
    if ((bp_flags_[address] & bp_notify_bit) && !sink_.bp_write(state_, address, state_.bp_[address])) {
        return fail(Error::sink_rejected, "GX sink rejected BP operation");
    }
    return true;
}

bool Decoder::charge_list(std::size_t size, unsigned depth, Budget& budget) {
    if (depth > limits_.max_display_list_depth) {
        return fail(Error::display_list_depth, "GX display-list nesting limit exceeded");
    }
    if (size > limits_.max_display_list_bytes) {
        return fail(Error::command_size, "GX display-list size limit exceeded");
    }
    if (size > limits_.max_expanded_bytes - budget.bytes) {
        return fail(Error::work_limit, "GX expanded byte limit exceeded");
    }
    budget.bytes += size;
    return true;
}

bool Decoder::execute_list(std::uint32_t address, std::size_t size, unsigned depth, Budget& budget) {
    if (!charge_list(size, depth, budget)) return false;
    ++counts_.lists;
    counts_.list_bytes += size;
    if (!size) return true;
    // A list's commands are stream commands, also when an injected call runs it.
    struct Stream { bool& injecting; bool was = injecting; ~Stream() { injecting = was; } } stream{injecting_};
    injecting_ = false;
    const std::uint64_t epoch = list_epoch();
    auto* cache = list_cache_.get();
    ListCache::StateEntry* state_hit = nullptr;
    if (epoch != 0 && cache && size >= ListCache::min_list_bytes && size <= ListCache::max_state_list_bytes) {
        state_hit = cache->find_state(address, static_cast<std::uint32_t>(size), true);
#if !defined(STARLET_GX_TRACE)
        if (state_hit && state_hit->source_gen != 0 && state_hit->validated_epoch == epoch &&
            state_.bp_mask_ == 0xffffff &&
            state_hit->total_commands <= limits_.max_commands - budget.commands) {
            state_hit->last_used = ++cache->clock;
            cache->apply_state(*this, *state_hit, budget);
            return true;
        }
#endif
    }
    // Canonical list memory is parsed in place, so draws name the source bytes.
    if (const auto borrowed = memory_.begin_borrow(address, size); borrowed.data) {
        struct End { MemoryReader& memory; ~End() { memory.end_borrow(); } } end{memory_};
        if (epoch != 0 && size >= ListCache::min_list_bytes && size <= ListCache::max_shape_list_bytes) {
            if (state_hit && state_hit->source_gen != 0) {
                const auto id = memory_.source_identity(borrowed.data, size);
                if (id.key == state_hit->source_key && id.generation == state_hit->source_gen) {
                    state_hit->validated_epoch = epoch;
                    state_hit->last_used = ++cache->clock;
                    if (state_.bp_mask_ == 0xffffff && state_hit->total_commands <= limits_.max_commands - budget.commands) {
                        cache->apply_state(*this, *state_hit, budget);
                        return true;
                    }
                    return parse_list(borrowed, depth, budget);
                }
                state_hit->valid = false;
            }
            if (cache) {
                if (auto* shape_hit = cache->find_shape(address, static_cast<std::uint32_t>(size), true)) {
                    bool valid = false;
                    if (shape_hit->source_gen != 0) {
                        if (shape_hit->validated_epoch == epoch && shape_hit->source_key == borrowed.data) {
                            valid = true;
                        } else {
                            const auto id = memory_.source_identity(borrowed.data, size);
                            if (id.key == shape_hit->source_key && id.generation == shape_hit->source_gen) {
                                shape_hit->validated_epoch = epoch;
                                valid = true;
                            }
                        }
                    }
                    if (valid) {
                        shape_hit->last_used = ++cache->clock;
                        if (shape_hit->layout_rev == state_.cp_layout_revision_) {
                            return cache->apply_shape(*this, *shape_hit, borrowed, budget);
                        }
                    } else {
                        shape_hit->valid = false;
                    }
                }
            }
            const auto id = memory_.source_identity(borrowed.data, size);
            if (id.generation != 0 && id.key != nullptr) {
                if (!cache) {
                    list_cache_.reset(new ListCache(memory_.domain_.id, epoch));
                    cache = list_cache_.get();
                }
                if (state_.bp_mask_ == 0xffffff && size <= ListCache::max_state_list_bytes) {
                    if (auto* compiled = cache->try_compile_state(*this, borrowed, address, true, id, epoch)) {
                        if (compiled->total_commands <= limits_.max_commands - budget.commands) {
                            cache->apply_state(*this, *compiled, budget);
                            return true;
                        }
                        return parse_list(borrowed, depth, budget);
                    }
                }
                if (auto* compiled = cache->try_compile_shape(*this, borrowed, address, true, id, epoch)) {
                    return cache->apply_shape(*this, *compiled, borrowed, budget);
                }
            }
        }
        return parse_list(borrowed, depth, budget);
    }
    std::array<std::uint8_t, 512> stack_bytes;
    std::vector<std::uint8_t> heap_bytes;
    std::uint8_t* dst = stack_bytes.data();
    if (size > stack_bytes.size()) {
        heap_bytes.resize(size);
        dst = heap_bytes.data();
    }
    if (!read_memory(address, dst, size)) {
        return false;
    }
    return parse_list({dst, size}, depth, budget);
}

// NOP runs, plain BP and CP writes and XF matrix-memory writes, applied with the general
// path's effects. A stream command (depth 0) also charges its bytes; a list's bytes were
// charged when the list was called. Anything else, or a limit, is left to the general path.
template <bool Stream>
Decoder::Fast Decoder::fast_command_loop(const std::uint8_t* p, std::size_t remaining, Budget& budget,
                                         std::size_t& consumed) {
    std::size_t pos = 0;
    std::size_t cmds_left = limits_.max_commands - budget.commands;
    std::size_t bytes_left = Stream ? (limits_.max_expanded_bytes - budget.bytes) : ~std::size_t{0};
    std::uint64_t f_bp = 0, f_cp = 0, f_xf = 0, f_nop = 0;
    const auto flush_accounting = [&] {
        budget.commands = limits_.max_commands - cmds_left;
        if constexpr (Stream) budget.bytes = limits_.max_expanded_bytes - bytes_left;
        counts_.fast_bp += f_bp;
        counts_.fast_cp += f_cp;
        counts_.fast_xf += f_xf;
        counts_.nops += f_nop;
        f_bp = f_cp = f_xf = f_nop = 0;
    };
    while (pos < remaining && cmds_left) {
        const std::uint8_t op = p[pos];
        const std::size_t rem = remaining - pos;
        if (op == 0x61) {
            if (rem < 5 || (Stream && bytes_left < 5)) break;
            const std::uint8_t addr = p[pos + 1];
            const std::uint8_t flags = bp_flags_[addr];
            if (flags & bp_plain_silent_bit) {
                if (state_.bp_mask_ != 0xffffff) break;
                const std::size_t max_rem = rem / 5;
                std::size_t max_n = std::min(max_rem, cmds_left);
                if constexpr (Stream) max_n = std::min(max_n, bytes_left / 5);
                const auto* cur = p + pos;
                const auto* const start = cur;
                const auto* const end = cur + max_n * 5;
                auto* const bp = state_.bp_.data();
                std::uint64_t rev_d = 0, bp_state_d = 0;
                unsigned a = addr;
                for (;;) {
                    const std::uint32_t value = be32(cur + 1) & 0xffffffu;
                    const std::uint32_t old_bp = bp[a];
                    if (old_bp != value) {
                        bp[a] = value;
                        const bool tev = (a & 0xf8u) == 0xe0u;
                        if (tev) {
                            const unsigned bank = (value >> 23) & 1u;
                            const std::uint32_t reg_val = value & 0x7fffffu;
                            auto& slot = state_.tev_registers_[bank][a - 0xe0u];
                            if (slot != reg_val) {
                                slot = reg_val;
                                if (bank) ++state_.tev_other_revision_;
                                else ++state_.tev_color_revision_;
                            }
                        }
                        state_.mark_bp(static_cast<std::uint8_t>(a));
                        ++rev_d;
                        if (!tev || (value & 0x800000u)) ++bp_state_d;
                        state_.bump_bp_categories(static_cast<std::uint8_t>(a), old_bp, value);
                    }
                    cur += 5;
                    if (cur >= end || cur[0] != 0x61) break;
                    a = cur[1];
                    if (!(bp_flags_[a] & bp_plain_silent_bit)) break;
                }
                const std::size_t bytes_done = static_cast<std::size_t>(cur - start);
                const std::size_t done = bytes_done / 5;
                pos += bytes_done;
                f_bp += done;
                cmds_left -= done;
                if constexpr (Stream) bytes_left -= bytes_done;
                if (rev_d) {
                    state_.revision_ += rev_d;
                    state_.bp_revision_ += rev_d;
                    state_.bp_state_revision_ += bp_state_d;
                }
                continue;
            }
            if (flags & bp_dropped_bit) {
                ++f_bp;
                --cmds_left;
                if constexpr (Stream) bytes_left -= 5;
                pos += 5;
                continue;
            }
            if ((flags & bp_plain_bit) && state_.bp_mask_ == 0xffffff) {
                const std::uint32_t value = be32(p + pos + 1) & 0xffffffu;
                ++f_bp;
                --cmds_left;
                if constexpr (Stream) bytes_left -= 5;
                const std::uint32_t old_bp = state_.bp_[addr];
                if (old_bp != value) {
                    state_.bp_[addr] = value;
                    const bool tev = (addr & 0xf8u) == 0xe0u;
                    if (tev) {
                        const unsigned bank = (value >> 23) & 1u;
                        const std::uint32_t reg_val = value & 0x7fffffu;
                        auto& slot = state_.tev_registers_[bank][addr - 0xe0u];
                        if (slot != reg_val) {
                            slot = reg_val;
                            if (bank) ++state_.tev_other_revision_;
                            else ++state_.tev_color_revision_;
                        }
                    }
                    state_.mark_bp(addr);
                    ++state_.revision_;
                    ++state_.bp_revision_;
                    if (!tev || (value & 0x800000u)) ++state_.bp_state_revision_;
                    state_.bump_bp_categories(addr, old_bp, value);
                }
                pos += 5;
                flush_accounting();
                if (!sink_.bp_write(state_, addr, value)) {
                    fail(Error::sink_rejected, "GX sink rejected BP operation");
                    return Fast::failed;
                }
                if (!status_) return Fast::failed;
                continue;
            }
            break;
        }
        if (op == 0x00) {
            if (!fast_nop_ || (Stream && !bytes_left)) break;
            std::size_t run = scan_nops(p + pos, rem);
            run = std::min(run, cmds_left);
            if constexpr (Stream) run = std::min(run, bytes_left);
            if (!run) break;
            f_nop += run;
            cmds_left -= run;
            if constexpr (Stream) bytes_left -= run;
            pos += run;
            continue;
        }
        if (op == 0x10) {
            if (!fast_xf_ || rem < 5 || p[pos + 1] != 0 || p[pos + 2] >= 16) break;
            const std::size_t count = std::size_t{p[pos + 2]} + 1;
            const std::size_t size = 5 + count * 4;
            const auto address = be16(p + pos + 3);
            if (rem < size || address + count > State::xf_words || (Stream && bytes_left < size)) break;
            apply_xf(address, p + pos + 5, count);
            ++f_xf;
            --cmds_left;
            if constexpr (Stream) bytes_left -= size;
            pos += size;
            continue;
        }
        if (op == 0x08) {
            if (rem < 6 || (Stream && bytes_left < 6) || !cp_flags_[p[pos + 1]]) break;
            const std::size_t max_rem = rem / 6;
            std::size_t max_n = std::min(max_rem, cmds_left);
            if constexpr (Stream) max_n = std::min(max_n, bytes_left / 6);
            const auto* cur = p + pos;
            const auto* const start = cur;
            const auto* const end = cur + max_n * 6;
            auto* const cp = state_.cp_.data();
            std::uint64_t rev_d = 0, layout_d = 0;
            std::uint8_t a = p[pos + 1];
            for (;;) {
                const std::uint32_t value = be32(cur + 2);
                if (cp[a] != value) {
                    cp[a] = value;
                    ++rev_d;
                    if (a < 0xa0) ++layout_d;
                }
                cur += 6;
                if (cur >= end || cur[0] != 0x08) break;
                a = cur[1];
                if (!cp_flags_[a]) break;
            }
            const std::size_t bytes_done = static_cast<std::size_t>(cur - start);
            const std::size_t done = bytes_done / 6;
            pos += bytes_done;
            f_cp += done;
            cmds_left -= done;
            if constexpr (Stream) bytes_left -= bytes_done;
            if (rev_d) {
                state_.revision_ += rev_d;
                state_.cp_revision_ += rev_d;
                state_.cp_layout_revision_ += layout_d;
            }
            continue;
        }
        break;
    }
    if (!pos) return Fast::none;
    flush_accounting();
    consumed = pos;
    return Fast::applied;
}

Decoder::Fast Decoder::fast_command(const std::uint8_t* p, std::size_t remaining, unsigned depth, Budget& budget,
                                    std::size_t& consumed) {
    return depth == 0 ? fast_command_loop<true>(p, remaining, budget, consumed)
                      : fast_command_loop<false>(p, remaining, budget, consumed);
}

void Decoder::apply_xf_host(std::size_t address, const std::uint32_t* words, std::size_t count) {
    auto* xf = state_.xf_.data() + address;
    if (address + count <= 0x1000) {
        bool changed = false;
        std::size_t i = 0;
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        auto diff = vdupq_n_u32(0);
        for (; i + 4 <= count; i += 4) {
            const auto value = vld1q_u32(words + i);
            diff = vorrq_u32(diff, veorq_u32(value, vld1q_u32(xf + i)));
            vst1q_u32(xf + i, value);
        }
        changed = vmaxvq_u32(diff) != 0;
#endif
        for (; i < count; ++i) {
            const auto word = words[i];
            changed |= xf[i] != word;
            xf[i] = word;
        }
        if (changed) {
            ++state_.revision_;
            ++state_.xf_memory_revision_;
            if (address + count > 0x500) ++state_.xf_post_light_revision_;
            if (address < 0x600 && address + count > 0x5f4) {
                ++state_.xf_register_revision_;
                ++state_.program_revision_;
            }
            state_.last_xf_memory_write_ = {state_.xf_memory_revision_, static_cast<std::uint16_t>(address),
                                            static_cast<std::uint16_t>(address + count)};
        }
        return;
    }
    if (address >= 0x1000) {
        bool register_changed = false;
        for (std::size_t j = 0; j < count; ++j) {
            const auto word = words[j];
            if (address + j == 0x1018 || address + j == 0x1019) {
                const unsigned first = address + j == 0x1018 ? 0 : 5;
                const unsigned latch_count = first == 0 ? 5 : 4;
                bool latched = false;
                for (unsigned m = 0; m < latch_count; ++m) {
                    const auto value = static_cast<std::uint8_t>((word >> (6 * m)) & 63);
                    latched |= state_.matrix_indices_[first + m] != value;
                    state_.matrix_indices_[first + m] = value;
                }
                if (latched) {
                    ++state_.revision_;
                    ++state_.matrix_index_revision_;
                }
            }
            if (xf[j] != word) {
                register_changed = true;
                state_.mark_xf(address + j);
                state_.bump_xf_categories(address + j);
                xf[j] = word;
            }
        }
        if (register_changed) {
            ++state_.revision_;
            ++state_.xf_register_revision_;
        }
        return;
    }
    const std::size_t memory_words = 0x1000 - address;
    bool memory_changed = false, register_changed = false;
    for (std::size_t i = 0; i < memory_words; ++i) {
        const auto word = words[i];
        memory_changed |= xf[i] != word;
        xf[i] = word;
    }
    for (std::size_t j = memory_words; j < count; ++j) {
        const auto word = words[j];
        if (address + j == 0x1018 || address + j == 0x1019) {
            const unsigned first = address + j == 0x1018 ? 0 : 5;
            const unsigned latch_count = first == 0 ? 5 : 4;
            bool latched = false;
            for (unsigned m = 0; m < latch_count; ++m) {
                const auto value = static_cast<std::uint8_t>((word >> (6 * m)) & 63);
                latched |= state_.matrix_indices_[first + m] != value;
                state_.matrix_indices_[first + m] = value;
            }
            if (latched) {
                ++state_.revision_;
                ++state_.matrix_index_revision_;
            }
        }
        if (xf[j] != word) {
            register_changed = true;
            state_.mark_xf(address + j);
            state_.bump_xf_categories(address + j);
            xf[j] = word;
        }
    }
    if (memory_changed && address < 0x600) {
        register_changed = true;
        ++state_.program_revision_;
    }
    if (memory_changed || register_changed) ++state_.revision_;
    if (memory_changed) {
        ++state_.xf_memory_revision_;
        ++state_.xf_post_light_revision_;
        state_.last_xf_memory_write_ = {state_.xf_memory_revision_, static_cast<std::uint16_t>(address), 0x1000};
    }
    if (register_changed) ++state_.xf_register_revision_;
}

bool Decoder::execute_indexed_xf(std::uint8_t opcode, std::uint32_t word) {
    const auto destination = word & 0xfffu;
    const auto count = ((word >> 12) & 15u) + 1u;
    const auto array = 12u + (opcode - 0x20u) / 8u;
    const std::uint64_t source = std::uint64_t{state_.cp_[0xa0 + array]} +
                                 std::uint64_t{word >> 16} * (state_.cp_[0xb0 + array] & 0xffu);
    std::array<std::uint8_t, 64> bytes;
    if (destination + count > 0x1000u) {
        return fail(Error::invalid_xf_range, "GX indexed XF transfer exceeds matrix memory");
    }
    if (source > std::numeric_limits<std::uint32_t>::max()) {
        return fail(Error::memory_read, "GX indexed XF address overflow");
    }
    if (!memory_.copy_indexed_xf(static_cast<std::uint8_t>(array), static_cast<std::uint32_t>(source), bytes.data(),
                                 count * 4u)) {
        return fail(Error::memory_read, "GX memory range is unavailable");
    }
    auto* xf = state_.xf_.data() + destination;
    bool changed = false;
    std::size_t i = 0;
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    auto diff = vdupq_n_u32(0);
    for (; i + 4 <= count; i += 4) {
        const auto value = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(bytes.data() + i * 4)));
        diff = vorrq_u32(diff, veorq_u32(value, vld1q_u32(xf + i)));
        vst1q_u32(xf + i, value);
    }
    changed = vmaxvq_u32(diff) != 0;
#endif
    for (; i < count; ++i) {
        const auto w = be32(bytes.data() + i * 4);
        changed |= xf[i] != w;
        xf[i] = w;
    }
    if (changed) {
        ++state_.revision_;
        ++state_.xf_memory_revision_;
        if (destination + count > 0x500u) ++state_.xf_post_light_revision_;
        if (destination < 0x600u && destination + count > 0x5f4u) {
            ++state_.xf_register_revision_;
            ++state_.program_revision_;
        }
        state_.last_xf_memory_write_ = {state_.xf_memory_revision_, static_cast<std::uint16_t>(destination),
                                        static_cast<std::uint16_t>(destination + count)};
    }
    return true;
}

void Decoder::latch_matrix_indices(const Draw& draw, std::uint8_t matrix_bytes, std::uint32_t total_verts) {
    const auto mode = draw.layout.position.mode;
    const auto stride = draw.layout.stride;
    const auto try_vertex = [&](const std::uint8_t* vertex) -> bool {
        if ((mode == AttributeMode::index8 && vertex[matrix_bytes] == 255) ||
            (mode == AttributeMode::index16 && be16(vertex + matrix_bytes) == 65535)) {
            return false;
        }
        bool changed = false;
        for (unsigned m = 0; m < draw.layout.matrix_indices.size(); ++m) {
            if (draw.layout.matrix_indices[m]) {
                const auto value = static_cast<std::uint8_t>(*vertex++ & 63u);
                changed |= state_.matrix_indices_[m] != value;
                state_.matrix_indices_[m] = value;
            }
        }
        if (changed) { ++state_.revision_; ++state_.matrix_index_revision_; }
        return true;
    };
    if (draw.runs) {
        for (std::size_t r = draw.run_count; r > 0; --r) {
            const auto& run = draw.runs[r - 1];
            const auto* base = draw.vertices.data + run.offset;
            for (std::size_t k = run.vertex_count; k > 0; --k) {
                if (try_vertex(base + (k - 1) * stride)) return;
            }
        }
    } else {
        for (std::size_t k = total_verts; k > 0; --k) {
            if (try_vertex(draw.vertices.data + (k - 1) * stride)) return;
        }
    }
}

void Decoder::apply_xf(std::size_t address, const std::uint8_t* words, std::size_t count) {
    auto* xf = state_.xf_.data() + address;
    if (address + count <= 0x1000) {
        bool memory_changed = false;
        std::size_t i = 0;
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        auto changed = vdupq_n_u32(0);
        for (; i + 4 <= count; i += 4) {
            const auto value = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(words + i * 4)));
            changed = vorrq_u32(changed, veorq_u32(value, vld1q_u32(xf + i)));
            vst1q_u32(xf + i, value);
        }
        memory_changed = vmaxvq_u32(changed) != 0;
#endif
        for (; i < count; ++i) {
            const auto word = be32(words + i * 4);
            memory_changed |= xf[i] != word;
            xf[i] = word;
        }
        if (memory_changed) {
            ++state_.revision_;
            ++state_.xf_memory_revision_;
            if (address + count > 0x500) ++state_.xf_post_light_revision_;
            if (address < 0x600 && address + count > 0x5f4) {
                ++state_.xf_register_revision_;
                ++state_.program_revision_;
            }
            state_.last_xf_memory_write_ = {state_.xf_memory_revision_, static_cast<std::uint16_t>(address),
                                            static_cast<std::uint16_t>(address + count)};
        }
        return;
    }
    if (address >= 0x1000) {
        bool register_changed = false;
        for (std::size_t j = 0; j < count; ++j) {
            const auto word = be32(words + j * 4);
            if (address + j == 0x1018 || address + j == 0x1019) {
                const unsigned first = address + j == 0x1018 ? 0 : 5;
                const unsigned latch_count = first == 0 ? 5 : 4;
                bool latched = false;
                for (unsigned m = 0; m < latch_count; ++m) {
                    const auto value = static_cast<std::uint8_t>((word >> (6 * m)) & 63);
                    latched |= state_.matrix_indices_[first + m] != value;
                    state_.matrix_indices_[first + m] = value;
                }
                if (latched) {
                    ++state_.revision_;
                    ++state_.matrix_index_revision_;
                }
            }
            if (xf[j] != word) {
                register_changed = true;
                state_.mark_xf(address + j);
                state_.bump_xf_categories(address + j);
                xf[j] = word;
            }
        }
        if (register_changed) {
            ++state_.revision_;
            ++state_.xf_register_revision_;
        }
        return;
    }
    bool memory_changed = false, register_changed = false;
    const std::size_t memory_words = 0x1000 - address;
    std::size_t i = 0;
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    auto changed = vdupq_n_u32(0);
    for (; i + 4 <= memory_words; i += 4) {
        const auto value = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(words + i * 4)));
        changed = vorrq_u32(changed, veorq_u32(value, vld1q_u32(xf + i)));
        vst1q_u32(xf + i, value);
    }
    memory_changed = vmaxvq_u32(changed) != 0;
#endif
    for (; i < memory_words; ++i) {
        const auto word = be32(words + i * 4);
        memory_changed |= xf[i] != word;
        xf[i] = word;
    }
    for (std::size_t j = memory_words; j < count; ++j) {
        const auto word = be32(words + j * 4);
        if (address + j == 0x1018 || address + j == 0x1019) {
            const unsigned first = address + j == 0x1018 ? 0 : 5;
            const unsigned latch_count = first == 0 ? 5 : 4;
            bool latched = false;
            for (unsigned m = 0; m < latch_count; ++m) {
                const auto value = static_cast<std::uint8_t>((word >> (6 * m)) & 63);
                latched |= state_.matrix_indices_[first + m] != value;
                state_.matrix_indices_[first + m] = value;
            }
            if (latched) {
                ++state_.revision_;
                ++state_.matrix_index_revision_;
            }
        }
        if (xf[j] != word) {
            register_changed = true;
            state_.mark_xf(address + j);
            state_.bump_xf_categories(address + j);
            xf[j] = word;
        }
    }
    if (memory_changed && address < 0x600) {
        register_changed = true;
        ++state_.program_revision_;
    }
    if (memory_changed || register_changed) ++state_.revision_;
    if (memory_changed) {
        ++state_.xf_memory_revision_;
        ++state_.xf_post_light_revision_;
        state_.last_xf_memory_write_ = {state_.xf_memory_revision_, static_cast<std::uint16_t>(address), 0x1000};
    }
    if (register_changed) ++state_.xf_register_revision_;
}

bool Decoder::parse_list(ByteView bytes, unsigned depth, Budget& budget) {
    // A host callback in a list may inject another CALL_DL. Keep both the work
    // and nesting limits of the enclosing call, including a caller-owned list.
    struct Scope {
        Budget*& current; Budget* previous; unsigned saved_depth;
        ~Scope() { current->list_depth = saved_depth; current = previous; }
    } scope{budget_, budget_, budget.list_depth};
    budget_ = &budget;
    budget.list_depth = depth;
    std::size_t offset = 0;
    while (offset < bytes.size) {
        std::size_t fast = 0;
        const auto applied = fast_command(bytes.data + offset, bytes.size - offset, depth, budget, fast);
        if (applied == Fast::failed) return false;
        if (applied == Fast::applied) { offset += fast; continue; }
        std::size_t consumed = 5;
        Parse result;
        if (!bp_command(bytes.data + offset, bytes.size - offset, depth, budget, result))
            result = command({bytes.data + offset, bytes.size - offset}, consumed, depth, budget);
        if (result == Parse::incomplete) {
            return fail(Error::truncated_command, "GX display list ends inside a command");
        }
        if (result == Parse::failed) {
            return false;
        }
        offset += consumed;
    }
    return true;
}

bool Decoder::bp_command(const std::uint8_t* input, std::size_t size, unsigned depth, Budget& budget, Parse& result) {
    if (size < 5 || input[0] != 0x61 || limits_.max_command_bytes < 5) return false;
    if (!injecting_ && limits_.host_opcodes.test(0x61)) return false;
    if (++budget.commands > limits_.max_commands || (depth == 0 && 5 > limits_.max_expanded_bytes - budget.bytes)) {
        fail(Error::work_limit, "GX command work limit exceeded");
        result = Parse::failed;
        return true;
    }
    if (depth == 0) budget.bytes += 5;
    ++counts_.general[0x61];
    result = stream_bp(be32(input + 1)) && status_ ? Parse::complete : Parse::failed;
    return true;
}

namespace {
struct HostCallback {
    bool& active;
    bool was = active;
    explicit HostCallback(bool& flag) : active(flag) { active = true; }
    ~HostCallback() { active = was; }
};
} // namespace

bool Decoder::stream_bp(std::uint32_t word) {
    const auto address = static_cast<std::uint8_t>(word >> 24);
    if (!injecting_ && limits_.dropped_bp.test(address)) return true;
    if (!injecting_ && limits_.filtered_bp.test(address)) {
        std::uint32_t value = word & 0xffffff;
        bool keep;
        {
            const HostCallback callback{host_callback_};
            keep = sink_.filter_bp(state_, address, value);
        }
        if (!keep) return status_.error == Error::none;
        word = std::uint32_t{address} << 24 | (value & 0xffffff);
    }
    return apply_bp(word);
}

Decoder::Parse Decoder::host_command(ByteView input, std::size_t& consumed, unsigned depth, Budget& budget) {
    consumed = 0;
    bool handled;
    {
        const HostCallback callback{host_callback_};
        handled = sink_.host_command(state_, input, consumed);
    }
    if (!handled) {
        fail(Error::sink_rejected, "GX sink rejected a host command");
        return Parse::failed;
    }
    if (!status_) return Parse::failed;
    if (!consumed || consumed > input.size) {
        fail(Error::truncated_command, "GX host command extends past its feed");
        return Parse::failed;
    }
    if (++budget.commands > limits_.max_commands || (depth == 0 && consumed > limits_.max_expanded_bytes - budget.bytes)) {
        fail(Error::work_limit, "GX command work limit exceeded");
        return Parse::failed;
    }
    if (depth == 0) budget.bytes += consumed;
    return Parse::complete;
}

void Decoder::set_texture_extent(std::uint8_t map, TextureExtent extent) {
    STARLET_GX_TRACE_DECODER(trace::Op::texture_extent, {}, std::uint32_t{map} | std::uint32_t{extent.width} << 4 | std::uint32_t{extent.height} << 18);
    if (map >= 8 || extent.width > 8192 || extent.height > 8192 || (!extent.width != !extent.height))
        throw std::invalid_argument("invalid host texture extent");
    auto& current = state_.texture_extents_[map];
    if (current == extent) return;
    current = extent;
    state_.draw_word(262 + map, std::uint32_t{extent.width} | (std::uint32_t{extent.height} << 16));
    ++state_.revision_;
    ++state_.bp_revision_;
    ++state_.bp_state_revision_;
    ++state_.texture_binding_revision_;
    ++state_.texture_state_revision_;
}

std::uint32_t Draw::total_vertices() const {
    if (!runs) return vertex_count;
    std::uint32_t total = 0;
    for (std::size_t r = 0; r < run_count; ++r) total += runs[r].vertex_count;
    return total;
}

Decoder::Parse Decoder::command(ByteView input, std::size_t& consumed, unsigned depth, Budget& budget) {
    consumed = 1;
    if (input.size == 0) {
        return Parse::incomplete;
    }
    const auto opcode = input.data[0];
    if (!injecting_ && limits_.host_opcodes.test(opcode)) return host_command(input, consumed, depth, budget);
    const VertexLayout* layout = nullptr;
    std::uint8_t matrix_bytes = 0;
    std::uint16_t vertex_count = 0;
    std::uint32_t total_verts = 0;
    if (opcode == 0 || opcode == 0x48) {
        consumed = 1;
    } else if (opcode == 0x08) {
        consumed = 6;
    } else if (opcode == 0x61 || opcode == 0x20 || opcode == 0x28 || opcode == 0x30 || opcode == 0x38) {
        consumed = 5;
    } else if (opcode == 0x40) {
        consumed = 9;
    } else if (opcode == 0x10) {
        consumed = 5;
        if (input.size >= 5) {
            if (input.data[1] != 0 || (input.data[2] & 0xf0) != 0) {
                fail(Error::invalid_input, "GX XF transfer count exceeds sixteen words");
                return Parse::failed;
            }
            consumed += (std::size_t{input.data[2]} + 1) * 4;
        }
    } else if (primitive(opcode)) {
        if (!runs_.empty()) runs_.clear();
        consumed = 3;
        if (input.size >= 3) {
            vertex_count = be16(input.data + 1);
            total_verts = vertex_count;
            auto& cached = layouts_[opcode & 7];
            if (cached.revision != state_.cp_layout_revision_) {
                std::string error;
                if (!state_.vertex_layout(opcode & 7, cached.layout, error)) {
                    cached.revision = ~std::uint64_t{0};
                    fail(Error::invalid_vertex_layout, error.c_str());
                    return Parse::failed;
                }
                cached.matrix_bytes = static_cast<std::uint8_t>(std::count(
                    cached.layout.matrix_indices.begin(), cached.layout.matrix_indices.end(), true));
                cached.revision = state_.cp_layout_revision_;
            }
            layout = &cached.layout;
            matrix_bytes = cached.matrix_bytes;
            consumed += layout->stride * vertex_count;
            if (limits_.merge_primitives && triangles(opcode) && vertex_count && input.size >= consumed) {
                while (consumed + 3 <= input.size && runs_.size() < 0xfffe) {
                    const auto next = input.data[consumed];
                    if (!injecting_ && limits_.host_opcodes.test(next)) break;
                    const std::uint16_t count = be16(input.data + consumed + 1);
                    const std::size_t bytes = 3 + layout->stride * count;
                    if ((next & 7) != (opcode & 7) || !triangles(next) || !count || total_verts + count > 0xffff ||
                        bytes > input.size - consumed || consumed + bytes > limits_.max_command_bytes)
                        break;
                    if (runs_.empty()) runs_.push_back({static_cast<std::uint8_t>(opcode & 0xf8), vertex_count, 0});
                    runs_.push_back({static_cast<std::uint8_t>(next & 0xf8), count, static_cast<std::uint32_t>(consumed)});
                    total_verts += count;
                    consumed += bytes;
                }
            }
        }
    } else {
        fail(Error::unknown_opcode, "unsupported GX opcode");
        return Parse::failed;
    }
    if (consumed > limits_.max_command_bytes) {
        fail(Error::command_size, "GX command size limit exceeded");
        return Parse::failed;
    }
    if (input.size < consumed) {
        return Parse::incomplete;
    }
    budget.commands += (layout && !runs_.empty()) ? runs_.size() : 1;
    if (budget.commands > limits_.max_commands || (depth == 0 && consumed > limits_.max_expanded_bytes - budget.bytes)) {
        fail(Error::work_limit, "GX command work limit exceeded");
        return Parse::failed;
    }
    if (depth == 0) {
        budget.bytes += consumed;
    }
    ++counts_.general[layout ? (opcode & 0xf8) : opcode];
    bool ok = true;
    if (opcode == 0x08) {
        const auto address = input.data[1];
        if (!supported_cp(address)) {
            ok = fail(Error::unsupported_register, "unsupported GX CP register");
        } else {
            const auto value = be32(input.data + 2);
            if (state_.cp_[address] != value) {
                state_.cp_[address] = value;
                ++state_.revision_;
                ++state_.cp_revision_;
                if (address < 0xa0) ++state_.cp_layout_revision_;
            }
        }
    } else if (opcode == 0x10) {
        const auto address = be16(input.data + 3);
        const auto count = (consumed - 5) / 4;
        if (address >= State::xf_words || count > State::xf_words - address) {
            ok = fail(Error::invalid_xf_range, "GX XF transfer exceeds state memory");
        } else {
            apply_xf(address, input.data + 5, count);
        }
    } else if (opcode == 0x20 || opcode == 0x28 || opcode == 0x30 || opcode == 0x38) {
        ok = execute_indexed_xf(opcode, be32(input.data + 1));
    } else if (opcode == 0x61) {
        ok = stream_bp(be32(input.data + 1));
    } else if (opcode == 0x40) {
        ok = execute_list(be32(input.data + 1), be32(input.data + 5), budget.list_depth + 1, budget);
    } else if (opcode == 0x48) {
        if (!sink_.invalidate_vertices()) {
            ok = fail(Error::sink_rejected, "GX sink rejected vertex-cache invalidation");
        }
    } else if (layout) {
        Draw draw;
        draw.primitive = opcode & 0xf8;
        draw.vat = opcode & 7;
        draw.vertex_count = vertex_count;
        draw.layout = *layout;
        draw.vertices = {input.data + 3, consumed - 3};
        if (!runs_.empty()) {
            draw.runs = runs_.data();
            draw.run_count = static_cast<std::uint16_t>(runs_.size());
        }
        if (!sink_.draw(state_, draw, memory_)) {
            ok = fail(Error::sink_rejected, "GX sink rejected draw");
        } else if (status_ && matrix_bytes && draw.vertex_count) {
            latch_matrix_indices(draw, matrix_bytes, total_verts);
        }
        if (!runs_.empty()) runs_.clear();
    }
    return ok && status_ ? Parse::complete : Parse::failed;
}

Status Decoder::feed(ByteView bytes) try {
    STARLET_GX_TRACE_DECODER(trace::Op::feed, bytes);
    if (!status_) {
        return status_;
    }
    if (feeding_) {
        fail(Error::reentrant_call, "GX decoder cannot be called from its callbacks");
        return status_;
    }
    if (bytes.size && !bytes.data) {
        fail(Error::invalid_input, "null GX command buffer");
        return status_;
    }
    feeding_ = true;
    Budget budget;
    budget_ = &budget;
    struct Guard { bool& active; Budget*& budget; ~Guard() { active = false; budget = nullptr; } } guard{feeding_, budget_};
    std::size_t offset = 0;
    while (offset < bytes.size || !pending_.empty()) {
        // A buffered command's size is fixed by bytes already received; parse once it can be complete.
        if (!pending_.empty() && pending_required_ > pending_.size() + (bytes.size - offset)) {
            pending_.insert(pending_.end(), bytes.data + offset, bytes.data + bytes.size);
            break;
        }
        if (pending_.empty()) {
            std::size_t fast = 0;
            const auto applied = fast_command(bytes.data + offset, bytes.size - offset, 0, budget, fast);
            if (applied == Fast::failed) break;
            if (applied == Fast::applied) { offset += fast; continue; }
        }
        std::size_t consumed = 5;
        const bool buffered = !pending_.empty();
        const auto input = buffered ? ByteView{pending_.data(), pending_.size()}
                                    : ByteView{bytes.data + offset, bytes.size - offset};
        Parse result;
        if (!bp_command(input.data, input.size, 0, budget, result)) result = command(input, consumed, 0, budget);
        if (result == Parse::failed) {
            if (!buffered && input.data[0] == 0x40 && consumed == 9 && input.size >= 9) status_.resume = offset + 9;
            break;
        }
        if (result == Parse::complete) {
            if (buffered) {
                pending_.clear();
            } else {
                offset += consumed;
            }
        } else if (buffered) {
            pending_required_ = consumed;
            const auto count = std::min(consumed - pending_.size(), bytes.size - offset);
            if (!count) {
                break;
            }
            pending_.insert(pending_.end(), bytes.data + offset, bytes.data + offset + count);
            offset += count;
        } else {
            pending_required_ = consumed;
            pending_.assign(bytes.data + offset, bytes.data + bytes.size);
            break;
        }
    }
    return status_;
} catch (...) {
    latch_exception();
    throw;
}

Status Decoder::inject(ByteView bytes) try {
    STARLET_GX_TRACE_DECODER(trace::Op::inject, bytes);
    if (!status_) return status_;
    if (feeding_ ? !host_callback_ : !pending_.empty()) {
        fail(Error::reentrant_call, feeding_ ? "GX commands can be injected only from host_command and filter_bp"
                                             : "GX commands cannot be injected inside a partial command");
        return status_;
    }
    if (bytes.size && !bytes.data) {
        fail(Error::invalid_input, "null GX command buffer");
        return status_;
    }
    Budget local;
    auto& budget = budget_ ? *budget_ : local;
    struct Guard {
        bool& feeding; bool& injecting; bool& callback; bool was_feeding, was_injecting, was_callback;
        ~Guard() { feeding = was_feeding; injecting = was_injecting; callback = was_callback; }
    } guard{feeding_, injecting_, host_callback_, feeding_, injecting_, host_callback_};
    feeding_ = injecting_ = true;
    host_callback_ = false;
    std::size_t offset = 0;
    while (offset < bytes.size) {
        std::size_t consumed = 5;
        Parse result;
        if (!bp_command(bytes.data + offset, bytes.size - offset, 0, budget, result))
            result = command({bytes.data + offset, bytes.size - offset}, consumed, 0, budget);
        if (result == Parse::failed) break;
        if (result == Parse::incomplete) {
            fail(Error::truncated_command, "injected GX command is incomplete");
            break;
        }
        offset += consumed;
    }
    return status_;
} catch (...) {
    latch_exception();
    throw;
}

Status Decoder::load_tlut(std::uint32_t control, ByteView palette) {
    STARLET_GX_TRACE_DECODER(trace::Op::load_tlut, palette, control);
    const std::uint8_t command[5] = {0x61, 0x65, static_cast<std::uint8_t>(control >> 16), static_cast<std::uint8_t>(control >> 8),
                                     static_cast<std::uint8_t>(control)};
    struct Guard {
        const ByteView*& source;
        ~Guard() { source = nullptr; }
    } guard{palette_source_};
    palette_source_ = &palette;
    return inject({command, sizeof command});
}

bool Decoder::extend_pending(ByteView bytes) {
    STARLET_GX_TRACE_DECODER(trace::Op::extend, bytes);
    if (!status_ || feeding_ || pending_.empty() || !bytes.data || pending_required_ <= pending_.size() + bytes.size) return false;
    pending_.insert(pending_.end(), bytes.data, bytes.data + bytes.size);
    STARLET_GX_TRACE_DECODER_RESULT(true);
    return true;
}

void Decoder::recover() {
    STARLET_GX_TRACE_DECODER(trace::Op::recover);
    if (feeding_) return;
    status_ = {};
    pending_.clear();
    pending_required_ = 0;
    runs_.clear();
}

Status Decoder::finish() try {
    STARLET_GX_TRACE_DECODER(trace::Op::finish);
    if (feeding_) {
        fail(Error::reentrant_call, "GX decoder cannot be finished from its callbacks");
    } else if (!pending_.empty()) {
        fail(Error::truncated_command, "GX FIFO ends inside a command");
    }
    return status_;
} catch (...) {
    latch_exception();
    throw;
}

Status Decoder::call_display_list(ByteView bytes, bool owned) try {
    STARLET_GX_TRACE_DECODER(trace::Op::call_list, bytes, owned);
    if (!status_) return status_;
    if (feeding_) {
        fail(Error::reentrant_call, "GX decoder cannot be called from its callbacks");
        return status_;
    }
    if (!pending_.empty()) {
        fail(Error::truncated_command, "GX display-list call is inside an unfinished command");
        return status_;
    }
    if (bytes.size && !bytes.data) {
        fail(Error::invalid_input, "null GX display list");
        return status_;
    }
    if (limits_.max_command_bytes < 9) {
        fail(Error::command_size, "GX command size limit exceeded");
        return status_;
    }
    if (limits_.max_expanded_bytes < 9) {
        fail(Error::work_limit, "GX command work limit exceeded");
        return status_;
    }
    feeding_ = true;
    struct Guard { bool& active; ~Guard() { active = false; } } guard{feeding_};
    Budget budget{1, 9};
    if (charge_list(bytes.size, 1, budget) && bytes.size) {
        const std::uint64_t epoch = list_epoch();
        if (epoch != 0 && bytes.size >= ListCache::min_list_bytes && bytes.size <= ListCache::max_shape_list_bytes) {
            auto* cache = list_cache_.get();
            const std::uint64_t ptr_key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(bytes.data));
            if (cache && bytes.size <= ListCache::max_state_list_bytes) {
                if (auto* hit = cache->find_state(ptr_key, static_cast<std::uint32_t>(bytes.size), false)) {
                    if (hit->source_key == bytes.data && hit->source_gen != 0 && hit->validated_epoch == epoch &&
                        state_.bp_mask_ == 0xffffff && hit->total_commands <= limits_.max_commands - budget.commands) {
                        hit->last_used = ++cache->clock;
                        cache->apply_state(*this, *hit, budget);
                        return status_;
                    }
                }
            }
            if (cache && owned) {
                if (auto* hit = cache->find_shape(ptr_key, static_cast<std::uint32_t>(bytes.size), false)) {
                    if (hit->source_key == bytes.data && hit->source_gen != 0 && hit->validated_epoch == epoch &&
                        hit->layout_rev == state_.cp_layout_revision_) {
                        hit->last_used = ++cache->clock;
                        cache->apply_shape(*this, *hit, bytes, budget);
                        return status_;
                    }
                }
            }
            const auto id = memory_.source_identity(bytes.data, bytes.size);
            if (id.generation != 0 && id.key != nullptr) {
                // A FIFO copy validates its own generation, not the live bytes at
                // id.key. Only an in-place read can authorize a pointer-only hit.
                const auto live_epoch = id.key == bytes.data ? epoch : 0;
                const std::uint64_t id_key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(id.key));
                if (cache && bytes.size <= ListCache::max_state_list_bytes) {
                    if (auto* hit = cache->find_state(id_key, static_cast<std::uint32_t>(bytes.size), false)) {
                        if (hit->source_key == id.key && hit->source_gen == id.generation) {
                            hit->validated_epoch = live_epoch;
                            hit->last_used = ++cache->clock;
                            if (state_.bp_mask_ == 0xffffff && hit->total_commands <= limits_.max_commands - budget.commands) {
                                cache->apply_state(*this, *hit, budget);
                                return status_;
                            }
                        } else {
                            hit->valid = false;
                        }
                    }
                }
                if (cache) {
                    if (auto* hit = cache->find_shape(id_key, static_cast<std::uint32_t>(bytes.size), false)) {
                        if (hit->source_key == id.key && hit->source_gen == id.generation) {
                            hit->validated_epoch = live_epoch;
                            hit->last_used = ++cache->clock;
                            if (hit->layout_rev == state_.cp_layout_revision_) {
                                if (owned) {
                                    cache->apply_shape(*this, *hit, bytes, budget);
                                } else {
                                    list_snapshot_.resize(bytes.size);
                                    std::memcpy(list_snapshot_.data(), bytes.data, bytes.size);
                                    cache->apply_shape(*this, *hit, {list_snapshot_.data(), list_snapshot_.size()}, budget);
                                }
                                return status_;
                            }
                        } else {
                            hit->valid = false;
                        }
                    }
                }
                if (!cache) {
                    list_cache_.reset(new ListCache(memory_.domain_.id, epoch));
                    cache = list_cache_.get();
                }
                if (state_.bp_mask_ == 0xffffff && bytes.size <= ListCache::max_state_list_bytes) {
                    if (auto* compiled = cache->try_compile_state(*this, bytes, id_key, false, id, live_epoch)) {
                        if (compiled->total_commands <= limits_.max_commands - budget.commands) {
                            cache->apply_state(*this, *compiled, budget);
                            return status_;
                        }
                    }
                }
                if (auto* compiled = cache->try_compile_shape(*this, bytes, id_key, false, id, live_epoch)) {
                    if (owned) {
                        cache->apply_shape(*this, *compiled, bytes, budget);
                    } else {
                        list_snapshot_.resize(bytes.size);
                        std::memcpy(list_snapshot_.data(), bytes.data, bytes.size);
                        cache->apply_shape(*this, *compiled, {list_snapshot_.data(), list_snapshot_.size()}, budget);
                    }
                    return status_;
                }
            }
        }
        if (owned) {
            parse_list(bytes, 1, budget);
        } else {
            list_snapshot_.resize(bytes.size);
            std::memcpy(list_snapshot_.data(), bytes.data, bytes.size);
            parse_list({list_snapshot_.data(), list_snapshot_.size()}, 1, budget);
        }
    }
    return status_;
} catch (...) {
    latch_exception();
    throw;
}

Status Decoder::write_u8(std::uint8_t value) { return feed({&value, 1}); }
Status Decoder::write_u16(std::uint16_t value) {
    const std::uint8_t bytes[] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    return feed({bytes, sizeof(bytes)});
}
Status Decoder::write_u32(std::uint32_t value) {
    const std::uint8_t bytes[] = {static_cast<std::uint8_t>(value >> 24), static_cast<std::uint8_t>(value >> 16),
                                static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
    return feed({bytes, sizeof(bytes)});
}
Status Decoder::write_f32(float value) {
    static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);
    std::uint32_t word;
    std::memcpy(&word, &value, sizeof(word));
    return write_u32(word);
}

} // namespace starlet::gx
