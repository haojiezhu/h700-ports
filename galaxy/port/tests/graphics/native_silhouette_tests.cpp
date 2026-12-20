#include "graphics/native_gx_sdk.hpp"
#include "Game/Util/DrawUtil.hpp"
#include "Game/Screen/ScreenAlphaCapture.hpp"
#include <JSystem/JUtility/JUTVideo.hpp>
#include <revolution/gx.h>
#undef gx
#include <cstdio>
#include <cstdlib>

// Supply only the screen dimensions and capture hooks used by the patched DrawUtil.
JUTVideo* JUTVideo::sManager = nullptr;
JUTVideo::JUTVideo(const GXRenderModeObj* mode) : mRenderObj(const_cast<GXRenderModeObj*>(mode)) { sManager = this; }
JUTVideo::~JUTVideo() { sManager = nullptr; }
namespace MR {
    s32 getScreenWidth() { return 608; }
    void captureScreenAlpha(s32) {}
    void loadScreenAlphaTexture(s32, GXTexMapID) {}
}

namespace {
using namespace galaxy::gx;
using namespace starlet::gx;
struct Driver : CommandSink, EfbPassBackend {
    bool in_place = false, alpha = false, dst = false, wrote_alpha = false;
    unsigned fills = 0, draws = 0;
    bool bp_write(const State&, std::uint8_t address, std::uint32_t value) override {
        if (address == 0x41) alpha = (value & (1 << 4)) != 0;
        if (address == 0x42) dst = (value & (1 << 8)) != 0;
        return true;
    }
    bool draw(const State&, const Draw&, MemoryReader&) override {
        ++draws;
        wrote_alpha = alpha && dst;
        return true;
    }
    bool invalidate_vertices() override { return true; }
    bool fills_by_alpha() const override { return in_place; }
    void fill_by_alpha(const EfbAlphaFill&) override {
        ++fills;
        wrote_alpha = alpha && dst;
    }
    void begin_offscreen() override { std::abort(); }
    void begin_offscreen(int, int) override { std::abort(); }
    int offscreen_top(int) const override { std::abort(); }
    void end_offscreen() override { std::abort(); }
};
void check(bool in_place) {
    Driver driver;
    driver.in_place = in_place;
    NativeGx context(driver);
    NativeGxBinding binding(context);
    context.set_pass_backend(&driver);
    MR::fillSilhouetteColor();
    if (!context.finish() || driver.fills != unsigned(in_place) || driver.draws != unsigned(!in_place) ||
        !driver.wrote_alpha || driver.alpha || driver.dst) {
        std::fprintf(stderr, "silhouette alpha state mismatch (in-place %d)\n", in_place);
        std::abort();
    }
}
}
int main() {
    GXRenderModeObj mode{};
    mode.efbHeight = 456;
    JUTVideo video(&mode);
    check(false);
    check(true);
}
