#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/texture.hpp"
#include <revolution/gx.h>
#include <revolution/vi.h>
#undef gx
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace galaxy::gx;

using namespace starlet::gx;
namespace {
u32 television = VI_NTSC;
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "GX startup: %s\n", reason); std::abort(); }
}
struct Sink : CommandSink {
    unsigned writes = 0;
    bool draw(const State&, const Draw&, MemoryReader&) override { return false; }
    bool bp_write(const State&, std::uint8_t, std::uint32_t) override { ++writes; return true; }
    bool invalidate_vertices() override { return true; }
};
void finish(NativeGx& context) {
    GXFlush();
    if (!context.finish()) {
        std::fprintf(stderr, "native error %u, decoder %s\n", unsigned(context.error()), context.decoder_status().message.c_str());
        std::abort();
    }
}
void startup_defaults() {
    alignas(32) static std::array<u8, 0x10000> fifo{};
    for (u32 mode : {u32(VI_NTSC), u32(VI_PAL), u32(VI_MPAL), u32(VI_EURGB60)}) {
        television = mode;
        Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
        auto* object = GXInit(fifo.data(), fifo.size());
        require(object != nullptr, "actual GXInit FIFO result"); finish(context);
        const unsigned height = mode == VI_PAL ? 528 : 480;
        require(context.state().xf(0x1012) == 1, "retained revision bits enable post-transform matrices");
        require(context.state().xf(0x103f) == 1 && context.state().xf(0x1009) == 0, "actual default texgen/channel counts");
        require(__GXData->cpDispSize == (0x4a000000u | 639u | ((height - 1) << 10)), "original regional display copy dimensions");
        require(__GXData->cpDispStride == 0x4d000028u, "original 640-pixel XFB stride");
        require(context.state().bp(0x4e) == 256 && context.state().bp(0x4f) == 0xff40 &&
                context.state().bp(0x50) == 0x4040 && context.state().bp(0x51) == 0xffffff, "default copy scale and clear words");
        require(context.poke_registers() == std::array<std::uint16_t, 5>{0x1f, 0xf038, 0, 0x700, 5} &&
                __GXData->perf0 == GX_PERF0_NONE && __GXData->perf1 == GX_PERF1_NONE,
                "retained SDK startup initializes actual PE poke and disabled metric state");
        require(context.source_count() == 2 && context.source_bytes() == 64, "bounded per-context startup sources");
        const auto dummy = context.state().cp(0xa0);
        std::array<u8, 32> data{}; data.fill(0xff);
        require(dummy && context.copy(dummy, data.data(), data.size()), "full-width default array token");
        for (auto value : data) require(value == 0, "canonical zero dummy array");
        for (unsigned attribute = 0; attribute < 16; ++attribute)
            require(context.state().cp(0xa0 + attribute) == dummy && context.state().cp(0xb0 + attribute) == 0,
                    "all disabled SDK array slots receive bounded defaults");
        for (unsigned map = 0; map < 8; ++map) {
            auto texture = capture_texture(context.state(), map, context);
            require(bool(texture), "actual default texture must remain readable after GXInit returns");
            require(texture.snapshot->descriptor().width == 4 && texture.snapshot->descriptor().height == 4 &&
                    texture.snapshot->descriptor().format == TextureFormat::ia8, "default texture metadata");
            for (auto value : texture.snapshot->levels()[0].rgba) require(value == 255, "actual white default texture pixels");
        }
        require(GXInit(fifo.data(), fifo.size()) == object, "same-context GX reinitialization"); finish(context);
        require(context.source_count() == 2 && context.source_bytes() == 64, "startup source registration is idempotent");
        std::printf("actual GXInit regional mode %u defaults passed\n", mode);
    }
}
void copy_state() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    GXSetDispCopySrc(17, 23, 320, 456);
    require(__GXData->cpDispSrc == (0x49000000u | 17u | (23u << 10)) &&
            __GXData->cpDispSize == (0x4a000000u | 319u | (455u << 10)), "display copy source state");
    GXSetTexCopySrc(3, 5, 128, 64);
    require(__GXData->cpTexSrc == (0x49000000u | 3u | (5u << 10)) &&
            __GXData->cpTexSize == (0x4a000000u | 127u | (63u << 10)), "texture copy source state");
    GXSetDispCopyDst(640, 456); require(__GXData->cpDispStride == 0x4d000028u, "XFB width produces 32-byte stride units");
    GXSetTexCopyDst(17, 9, GX_TF_I4, GX_TRUE);
    require(__GXData->cpTexStride == 0x4d000003u && !__GXData->cpTexZ && (__GXData->cpTex & (1u << 9)), "I4 copy tile count and mip filter");
    GXSetTexCopyDst(17, 9, GX_TF_RGBA8, GX_FALSE);
    require(__GXData->cpTexStride == 0x4d00000au && !(__GXData->cpTex & (1u << 9)), "RGBA8 copy uses two component tiles");
    GXSetTexCopyDst(17, 9, GX_TF_Z16, GX_FALSE);
    require(__GXData->cpTexZ && (__GXData->cpTex & 0x78) == 0x38, "Z16 copy remaps PE format");
    GXSetCopyClamp(GX_CLAMP_TOP); require((__GXData->cpDisp & 3) == 1 && (__GXData->cpTex & 3) == 1, "copy clamp is shared by display and texture state");
    GXSetCopyClamp(GX_CLAMP_BOTTOM); require((__GXData->cpDisp & 3) == 2 && (__GXData->cpTex & 3) == 2, "copy clamp clears prior bits");
    GXSetDispCopyGamma(GX_GM_2_2); require((__GXData->cpDisp & 0x180) == 0x100, "display gamma bits");
    GXSetDispCopyFrame2Field(GX_COPY_INTLC_EVEN);
    require(((__GXData->cpDisp >> 12) & 3) == GX_COPY_INTLC_EVEN && (__GXData->cpTex & 0x3000) == 0, "field mode affects only display copies");
    require(GXGetNumXfbLines(456, 1) == 456 && GXSetDispCopyYScale(1) == 456, "unity copy scale");
    require(GXGetNumXfbLines(456, 1.5f) == 686 && GXSetDispCopyYScale(1.5f) == 686, "original quantized copy-height formula");
    require(GXGetYScaleFactor(480, 576) == 1.2f && GXGetNumXfbLines(480, 1.2f) == 576, "original Y-scale factor exact-height case");
    require(GXGetYScaleFactor(528, 576) == 575.0f / 528.0f, "original adjustment loop chooses the last non-overshooting scale");
    GXSetCopyClear({0x12, 0x34, 0x56, 0x78}, 0xabcdef);
    u8 samples[12][2]; for (unsigned i = 0; i < 12; ++i) { samples[i][0] = i % 4 + 1; samples[i][1] = i % 3 + 5; }
    const u8 filter[7]{1, 2, 3, 4, 5, 6, 7};
    GXSetCopyFilter(GX_TRUE, samples, GX_TRUE, filter); finish(context);
    require(context.state().bp(1) == 0x736251 && context.state().bp(0x53) == 0x103081 &&
            context.state().bp(0x54) == 0x7185, "actual multisample/filter packing");
    require(context.state().bp(0x4f) == 0x7812 && context.state().bp(0x50) == 0x3456 &&
            context.state().bp(0x51) == 0xabcdef, "copy clear preserves RGBA channel order and Z");
    GXSetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr); GXClearBoundingBox(); finish(context);
    require(context.state().bp(1) == 0x666666 && context.state().bp(0x53) == (21u << 12 | 22u << 18) &&
            context.state().bp(0x54) == 21 && context.state().bp(0x55) == 1023 && context.state().bp(0x56) == 1023,
            "disabled filter and bounding-box initial words");
}
void unsupported_scales() {
    for (f32 scale : {0.0f, -1.0f, .5f, std::numeric_limits<f32>::quiet_NaN()}) {
        Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
        require(GXSetDispCopyYScale(scale) == 0 && context.error() != NativeError::none && sink.writes == 0,
                "invalid scale must fail before emission or division by zero");
    }
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    require(GXGetYScaleFactor(0, 480) == 0 && context.error() != NativeError::none, "zero-height scaling must fail explicitly");
}
}
extern "C" u32 VIGetTvFormat() { return television; }
int main() {
    require(GXGetNumXfbLines(456, 1.0f) == 456 && GXGetYScaleFactor(480, 576) == 1.2f,
            "valid SDK scale calculations do not require a bound graphics context");
    startup_defaults(); copy_state(); unsupported_scales();
    std::puts("native GX startup and copy-state SDK formulas passed; copy effects/fences are separate");
}
