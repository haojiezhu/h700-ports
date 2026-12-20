#include "starlet/gx/draw.hpp"
#include "graphics/native_gx_sdk.hpp"
#include <revolution/thp.h>
#undef gx
#include <array>
#include <cstdio>
#include <stdexcept>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
struct Sink : CommandSink {
    TextureCache cache;
    std::shared_ptr<const DrawPacket> packet;
    bool draw(const State &s, const Draw &d, MemoryReader &memory) override {
        auto result = capture_draw(s, d, memory, {}, TextureCmprModel::gx_candidate_v1, &cache);
        if (!result)
            throw std::runtime_error(result.status.message);
        packet = result.packet;
        return true;
    }
    bool bp_write(const State &, std::uint8_t, std::uint32_t) override { return true; }
    bool invalidate_vertices() override { return true; }
};
} // namespace
int main() {
    try {
        Sink sink;
        NativeGx context(sink);
        NativeGxBinding binding(context);
        std::array<std::uint8_t, 128> y;
        std::array<std::uint8_t, 32> u, v;
        y.fill(31);
        u.fill(71);
        v.fill(129);
        auto ys = context.register_source(y.data(), y.size(), SourceEncoding::canonical_big_endian);
        auto us = context.register_source(u.data(), u.size(), SourceEncoding::canonical_big_endian);
        auto vs = context.register_source(v.data(), v.size(), SourceEncoding::canonical_big_endian);
        check(ys && us && vs, "stable movie plane registrations");
        GXRenderModeObj mode{};
        mode.fbWidth = 640;
        mode.efbHeight = 456;
        GXSetFieldMask(GX_TRUE, GX_TRUE);
        GXSetFieldMode(GX_FALSE, GX_FALSE);
        GXSetCullMode(GX_CULL_NONE);
        GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GXSetScissorBoxOffset(0, 0);
        GXSetZTexture(GX_ZT_DISABLE, GX_TF_Z8, 0);
        THPGXSetTexObjFilter(GX_LINEAR);
        for (unsigned frame = 0; frame < 4; ++frame) {
            y.fill(31 + frame);
            THPGXYuv2RgbSetup(&mode);
            THPGXYuv2RgbDraw(y.data(), u.data(), v.data(), -96, 44, 16, 8, 832, 368);
            THPGXRestore();
            check(context.finish(), "primary movie draw finishes");
            check(sink.packet && sink.packet->texture_mask == 7 && sink.packet->vertices->indices().size() == 6,
                  "primary four-stage YUV movie quad");
            for (unsigned map = 0; map < 3; ++map) {
                const auto &levels = sink.packet->textures[map]->levels();
                check(levels.size() == 1, "movie has one mip");
                const auto expected = map == 0 ? 31 + frame : map == 1 ? 71 : 129;
                for (auto pixel : levels[0].rgba)
                    check(pixel == expected, "movie plane sample bytes and current-frame cache");
            }
            auto plan = plan_gles_draw(*sink.packet);
            if (!plan)
                throw std::runtime_error(plan.status.message);
            check(context.source_count() == 3, "repeated frames must reuse source registrations");
        }
        ys.reset();
        us.reset();
        vs.reset();
        check(!context.source_count(), "movie leases retire before pixels");
        check(sink.packet->textures[0]->levels()[0].rgba[0] == 34, "captured movie frame owns its pixels");
        std::puts("primary THP YUV draw and stable mutable plane contracts passed");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "THP draw: %s\n", e.what());
        return 1;
    }
}
