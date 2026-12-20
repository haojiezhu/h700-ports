#include "graphics/native_gx_sdk.hpp"
#include <revolution/gx.h>
#undef gx
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool value, const char* why) { if (!value) { std::fprintf(stderr, "native bloom: %s\n", why); std::abort(); } }
std::vector<std::string> events;
struct Sink : CommandSink {
    bool draw(const State&, const Draw&, MemoryReader&) override { throw std::runtime_error("unexpected synthetic draw"); }
    bool bp_write(const State&, std::uint8_t address, std::uint32_t) override {
        if (address == 0x41) events.push_back("blend");
        return true;
    }
    bool invalidate_vertices() override { return true; }
};
struct Bloom : EfbBloomBackend {
    EfbBloom last;
    unsigned fresh = 0, repeats = 0;
    void begin_bloom() override { events.push_back("begin"); }
    void end_bloom(const EfbBloom& value) override { events.push_back("end"); last = value; ++fresh; }
    void repeat_bloom(std::uint8_t intensity) override { last.intensity = intensity; ++repeats; }
};
struct Passes : EfbPassBackend {
    EfbAlphaFill last;
    bool fills_by_alpha() const override { return true; }
    void fill_by_alpha(const EfbAlphaFill& value) override { events.push_back("fill"); last = value; }
    void begin_offscreen() override { events.push_back("offscreen"); }
    void begin_offscreen(int width, int height) override { events.push_back("offscreen " + std::to_string(width) + "x" + std::to_string(height)); }
    int offscreen_top(int height) const override { return 456 - height; }
    void end_offscreen() override { events.push_back("onscreen"); }
};
template <class F> void rejects(F action, const char* why) {
    bool failed = false;
    try { action(); } catch (const std::logic_error&) { failed = true; }
    require(failed, why);
}
void ordered(NativeGx& context, Bloom& bloom) {
    events.clear();
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    begin_bound_bloom();
    require(bound_bloom_open(), "begin opens the bloom");
    rejects([] { begin_bound_bloom(); }, "blooms do not nest");
    rejects([&] { context.set_bloom_backend(nullptr); }, "the backend stays while a bloom is open");
    GXSetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
    EfbBloom parameters; parameters.intensity = 77; parameters.level2[35] = {{0.25f, -0.5f}};
    end_bound_bloom(parameters);
    require(!bound_bloom_open(), "end closes the bloom");
    context.drain();
    require((events == std::vector<std::string>{"blend", "begin", "blend", "end"}), "bloom calls follow the commands before them");
    require(bloom.last.intensity == 77 && bloom.last.level2[35][1] == -0.5f, "parameters reach the backend");
}
void reuse(Sink& sink, bool threaded) {
    struct Display : DisplayCopyBackend, GpuCompletionBackend {
        void copy_display(const DisplayCopy&, std::uint8_t*, std::size_t) override {}
        void wait_until_idle() override {}
    } display;
    Bloom bloom, replacement;
    NativeGx context(sink, {}, &display, nullptr, &display);
    NativeGxBinding binding(context);
    context.set_bloom_backend(&bloom);
    bool continuous = true;
    context.set_effect_reuse([&] { return continuous; });
    alignas(32) static std::uint8_t xfb[512];
    context.register_framebuffer(xfb, sizeof xfb);
    GXSetDispCopySrc(0, 0, 16, 16); GXSetDispCopyDst(16, 16); GXSetDispCopyYScale(1);
    if (threaded) context.start_worker([] {}, [] {});
    auto picture = [] { GXCopyDisp(xfb, GX_FALSE); };
    EfbBloom params;
    int a, b;
    auto chain = [&](const void* effect, bool repeat, const char* why, bool per_model = true) {
        begin_bound_bloom(effect, params, per_model);
        require(bound_bloom_repeats() == repeat, why);
        end_bound_bloom();
    };
    auto fresh = [&] { chain(&a, false, "the source picture draws its own chain"); picture(); };
    fresh();
    params.intensity = 73;
    chain(&a, true, "the second matching picture can composite with a new intensity"); picture();
    context.drain();
    require(bloom.fresh == 1 && bloom.repeats == 1 && bloom.last.intensity == 73,
            "the first picture refreshes the chain before any repeat");
    fresh(); chain(&b, false, "a new effect needs its own source"); picture();
    fresh(); ++params.threshold; chain(&a, false, "changed threshold"); picture();
    fresh(); ++params.level1_weight; chain(&a, false, "changed tap weight"); picture();
    fresh(); params.level2[35][1] = .1f; chain(&a, false, "changed tap offsets"); picture();
    fresh(); chain(&a, false, "changed source mode", false); picture();
    fresh(); continuous = false; chain(&a, false, "a logic gap breaks continuity"); picture();
    continuous = true;
    chain(&a, true, "repeating resumes after two consecutive pictures");
    chain(&a, false, "a second chain cannot repeat the first"); picture();
    context.complete_draw_syncs();
    chain(&a, false, "first chain in a multiple-chain picture");
    chain(&b, false, "second chain in a multiple-chain picture"); picture();
    chain(&b, false, "the second chain cannot become next picture's first"); picture();
    fresh(); context.complete_draw_syncs();
    chain(&a, false, "scene teardown invalidates even an identical effect address"); picture();
    context.set_bloom_backend(&replacement);
    chain(&a, false, "the new backend has no retained textures"); picture();
    fresh(); picture(); chain(&a, false, "a picture with no bloom breaks continuity"); picture();
    chain(nullptr, false, "a missing identity cannot match"); picture();
    chain(nullptr, false, "anonymous chains always draw"); picture();
    if (threaded) context.stop_worker();
    require(replacement.repeats == 0, "the replacement backend receives only fresh chains");
}
// The port's own passes follow the commands before them as well.
void passes(NativeGx& context, Passes& backend) {
    events.clear();
    require(bound_fills_by_alpha() && bound_offscreen_available(), "a backend enables the passes");
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    require(begin_bound_offscreen(160, 144) == 312, "an offscreen pass holds the EFB's lowest rows");
    rejects([] { begin_bound_offscreen(160, 160); }, "offscreen passes do not nest");
    GXSetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
    end_bound_offscreen();
    rejects([] { end_bound_offscreen(); }, "an offscreen end requires a begin");
    fill_bound_by_alpha({{{1, 2, 3, 4}}, 5});
    context.drain();
    require((events == std::vector<std::string>{"blend", "offscreen 160x144", "blend", "onscreen", "fill"}), "passes keep their place among the commands");
    require(backend.last.color[2] == 3 && backend.last.threshold == 5, "a fill's colour and threshold reach the backend");
}
}
int main() {
    Sink sink;
    reuse(sink, false);
    reuse(sink, true);
    {
        NativeGx context(sink); NativeGxBinding binding(context);
        require(!bound_bloom_available(), "no backend, no host bloom");
        rejects([] { begin_bound_bloom(); }, "begin requires a backend");
    }
    {
        Bloom bloom; NativeGx context(sink); NativeGxBinding binding(context);
        context.set_bloom_backend(&bloom);
        require(bound_bloom_available(), "a backend enables host bloom");
        rejects([] { end_bound_bloom({}); }, "end requires a begin");
        ordered(context, bloom);
        context.start_worker([] {}, [] {});
        ordered(context, bloom);
        require(!bound_fills_by_alpha() && !bound_offscreen_available(), "no backend, no passes");
        Passes backend; context.set_pass_backend(&backend);
        passes(context, backend);
        context.stop_worker();
        passes(context, backend);
    }
    std::puts("native bloom and pass availability, pairing, ordering and parameters passed");
}
