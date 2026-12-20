#include "direct_limits.hpp"

#include "starlet/gx/decoder.hpp"
#include "starlet/gx/raster.hpp"

#include <iostream>
#include <stdexcept>

using namespace starlet::gx;
namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Memory : MemoryReader {
    bool copy(std::uint32_t, std::uint8_t*, std::size_t) override { return false; }
};
struct Sink : CommandSink {
    bool draw(const State&, const Draw&, MemoryReader&) override { return true; }
    bool bp_write(const State&, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};

// Animal Crossing's inventory hand over an item, as logged on a Miyoo Flip: a 64x64 viewport
// at column 160.5, row 208.5 of the 640x480 frame.
void animal_crossing_hand() {
    EfbLayout efb; efb.height = 480;
    Memory memory; Sink sink; Decoder decoder(memory, sink, {}, efb);
    auto bp = [&](unsigned reg, std::uint32_t word) {
        check(bool(decoder.write_u8(0x61)) && bool(decoder.write_u32((reg << 24) | word)), "BP write");
    };
    const float viewport[] = {32, -32, 16760815, 534.5f, 582.5f, 16760815};
    for (unsigned i = 0; i < 6; ++i)
        check(bool(decoder.write_u8(0x10)) && bool(decoder.write_u32(0x101a + i)) &&
              bool(decoder.write_f32(viewport[i])), "XF write");
    bp(0x00, 0x008412); bp(0x20, 0x156156); bp(0x21, 0x3d5335); bp(0x59, 0x02acab);
    bp(0x40, 0x13); bp(0x41, 0x0054ad); bp(0x42, 0); bp(0x43, 0x41); bp(0x44, 3); bp(0x68, 0);
    const auto c = capture_raster(decoder.state()); check(bool(c), "hand capture");

    GlesDirectLimits direct;
    aurora::starlet_backend::configure_direct(direct);
    const auto p = plan_gles_raster_fast(*c.snapshot, direct.guard_band, direct.fractional_viewport);
    check(bool(p), "the hand is drawn");
    const auto& v = p.plan.viewport;
    check(v.x == 161 && v.y == 207 && v.width == 64 && v.height == 64, "rounded hand viewport");
    const auto& s = p.plan.scissor;
    check(s.x == 161 && s.y == 207 && s.width == 64 && s.height == 64, "scissor clipped to the hand");
}
} // namespace

int main() {
    try {
        animal_crossing_hand();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
