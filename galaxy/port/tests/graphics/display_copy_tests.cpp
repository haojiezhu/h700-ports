#include "graphics/native_gx_sdk.hpp"
#include "graphics/native_gx_writer.h"
#include <JSystem/JUtility/JUTDirectPrint.hpp>
#include <revolution/gx.h>
#undef gx
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool v, const char *why) {
    if (!v) {
        std::fprintf(stderr, "display copy: %s\n", why);
        std::abort();
    }
}
template <class F> void rejects(F f, const char *why) {
    bool caught = false;
    try {
        f();
    } catch (const std::exception &) {
        caught = true;
    }
    require(caught, why);
}
struct Sink : CommandSink {
    bool draw(const State &, const Draw &, MemoryReader &) override {
        throw std::runtime_error("unexpected draw");
    }
    bool bp_write(const State &, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
constexpr int efb_width = EfbLayout::width;
constexpr int efb_height = EfbLayout{}.height;
struct Backend : DisplayCopyBackend {
    std::vector<std::uint8_t> source = std::vector<std::uint8_t>(std::size_t(efb_width) * efb_height * 4, 0);
    DisplayCopy last;
    unsigned calls = 0;
    bool fail = false;
    void copy_display(const DisplayCopy &p, std::uint8_t *output, std::size_t size) override {
        if (fail)
            throw std::runtime_error("copy driver failed");
        auto expected = copy_display_reference(p, {source.data(), source.size()});
        require(expected.size() <= size, "backend capacity");
        for (int y = 0; y < p.height; ++y)
            std::copy_n(expected.data() + y * p.stride, p.width * 2, output + y * p.stride);
        last = p;
        ++calls;
    }
};
void state() {
    GXSetDispCopySrc(0, 0, 16, 16);
    GXSetDispCopyDst(16, 16);
    GXSetDispCopyYScale(1);
    GXSetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GXSetCopyClamp(static_cast<GXFBClamp>(GX_CLAMP_TOP | GX_CLAMP_BOTTOM));
    GXSetDispCopyGamma(GX_GM_1_0);
    GXSetDispCopyFrame2Field(GX_COPY_PROGRESSIVE);
    GXSetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr);
    GXSetColorUpdate(GX_TRUE);
    GXSetAlphaUpdate(GX_TRUE);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
}
void rgba(Backend &b, int x, int y, std::array<std::uint8_t, 4> c) {
    std::copy(c.begin(), c.end(), b.source.begin() + (std::size_t(efb_height - 1 - y) * efb_width + x) * 4);
}
void sdk_and_pixels() {
    Sink sink;
    Backend backend;
    NativeGx context(sink, {}, nullptr, nullptr, &backend);
    NativeGxBinding binding(context);
    state();
    alignas(32) std::array<std::uint8_t, 512 + 64> storage;
    storage.fill(0xee);
    auto *pixels = storage.data() + 32;
    require(reinterpret_cast<std::uintptr_t>(pixels) > UINT32_MAX,
            "native destination retains pointer width");
    galaxy_gx_register_framebuffer(pixels, 512);
    galaxy_gx_register_framebuffer(pixels, 512);
    rejects([&] { galaxy_gx_register_framebuffer(pixels + 32, 512); }, "overlap rejected");
    rejects([&] { galaxy_gx_register_framebuffer(pixels + 1, 32); }, "unaligned output rejected");
    rejects([&] { context.framebuffer(pixels); }, "uncopied memory not presented as ready");
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x)
            rgba(backend, x, y, {{255, 0, 0, 255}});
    GXCopyDisp(pixels, GX_FALSE);
    require(backend.calls == 1, "actual SDK copy routed to backend");
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; x += 2) {
            auto at = y * 32 + x * 2;
            require(pixels[at] == 81 && pixels[at + 1] == 90 && pixels[at + 2] == 81 && pixels[at + 3] == 239,
                    "primary decimal RGB-to-YUV coefficients, canonical byte order");
        }
    for (unsigned i = 0; i < 32; ++i)
        require(storage[i] == 0xee && storage[i + 544] == 0xee, "copy canaries");
    auto view = bound_framebuffer(pixels);
    require(view.bytes.data == pixels && view.width == 16 && view.height == 16 && view.stride == 32,
            "completed framebuffer identity/geometry");
    auto decoded = decode_framebuffer_reference(view);
    require(decoded[0] == 253 && decoded[1] == 0 && decoded[2] == 0 && decoded[3] == 255,
            "limited-range presentation conversion");
    const u8 filter[7]{32, 0, 32, 0, 0, 0, 0};
    GXSetCopyFilter(GX_FALSE, nullptr, GX_TRUE, filter);
    for (int x = 0; x < 16; ++x) {
        rgba(backend, x, 0, {{0, 0, 0, 255}});
        rgba(backend, x, 1, {{255, 255, 255, 255}});
    }
    GXCopyDisp(pixels, GX_FALSE);
    require(backend.last.filter == std::array<unsigned, 3>{{32, 32, 0}} && pixels[0] == 16 &&
                pixels[32] == 125,
            "game's captured two-row filter and top clamp");
    GXSetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr);
    GXSetPixelFmt(GX_PF_RGBA6_Z24, GX_ZC_LINEAR);
    GXSetCopyClear({63, 127, 254, 21}, 0x123456);
    GXSetScissor(20, 30, 1, 1);
    GXSetColorUpdate(GX_FALSE);
    GXSetAlphaUpdate(GX_TRUE);
    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
    GXCopyDisp(pixels, GX_TRUE);
    require(backend.last.clear && !backend.last.clear->color_write && backend.last.clear->alpha_write &&
                !backend.last.clear->depth_write && backend.last.clear->depth == 0x123456,
            "copy clear retains independent update masks and Z");
    require(backend.last.clear->tile[0] == std::array<std::uint8_t, 4>{{60, 125, 255, 20}} &&
                backend.last.clear->rectangle.x == 0 && backend.last.clear->rectangle.width == 16,
            "copy clear converts format and ignores raster scissor");
    JUTDirectPrint print;
    print.changeFrameBuffer(pixels, 16, 16);
    print.erase(0, 0, 2, 1);
    require(pixels[0] == 0x10 && pixels[1] == 0x80 && pixels[2] == 0x10 && pixels[3] == 0x80,
            "primary direct print writes canonical XFB bytes");
    print.drawChar(0, 1, 0);
    for (unsigned i = 0; i < 32; ++i)
        require(storage[i] == 0xee && storage[i + 544] == 0xee, "direct print canaries");
    const auto calls = backend.calls;
    rejects([&] { GXCopyDisp(pixels + 32, GX_FALSE); }, "interior output not registered");
    GXSetDispCopyGamma(GX_GM_1_7);
    rejects([&] { GXCopyDisp(pixels, GX_FALSE); }, "unsupported gamma explicit");
    GXSetDispCopyGamma(GX_GM_1_0);
    GXSetDispCopyYScale(1.5f);
    rejects([&] { GXCopyDisp(pixels, GX_FALSE); }, "unsupported scale explicit");
    GXSetDispCopyYScale(1);
    GXSetDispCopyDst(640, 16);
    rejects([&] { GXCopyDisp(pixels, GX_FALSE); }, "output over capacity rejected");
    GXSetDispCopyDst(16, 16);
    require(backend.calls == calls && context.error() == NativeError::none,
            "validation failures do not execute or poison backend");
    backend.fail = true;
    rejects([&] { GXCopyDisp(pixels, GX_FALSE); }, "driver failure propagates");
    require(context.error() == NativeError::processing_exception, "copy failure latches");
    rejects([&] { bound_framebuffer(pixels); }, "failed GX cannot present stale framebuffer");
}
void boundaries() {
    Sink sink;
    Backend backend;
    NativeGx context(sink, {}, nullptr, nullptr, &backend);
    NativeGxBinding binding(context);
    state();
    alignas(32) std::array<std::uint8_t, 2048> outputs{};
    for (unsigned i = 0; i < 3; ++i)
        context.register_framebuffer(outputs.data() + 512 * i, 512);
    rejects([&] { context.register_framebuffer(outputs.data() + 1536, 512); }, "three-buffer bound");
    GXSetDispCopySrc(0, 0, 17, 16);
    rejects([&] { GXCopyDisp(outputs.data(), GX_FALSE); }, "odd YUYV source width");
    GXSetDispCopySrc(0, 0, 16, 16);
    const u8 filter[7]{32, 0, 32, 0, 0, 0, 0};
    GXSetCopyFilter(GX_FALSE, nullptr, GX_TRUE, filter);
    GXSetCopyClamp(GX_CLAMP_NONE);
    rejects([&] { GXCopyDisp(outputs.data(), GX_FALSE); }, "unclamped outside-EFB sampling rejected");
    require(!backend.calls, "invalid copies emit no backend operations");
}
} // namespace
int main() {
    sdk_and_pixels();
    boundaries();
    std::puts("actual GX display copy, canonical XFB memory, masks, primary direct print and failure "
              "boundaries passed");
}
