#include "application/native_boot.hpp"
#include "compat/native_heap.hpp"
#include "starlet/gx/gles/renderer.hpp"
#include "graphics/native_gx_sdk.hpp"
#include "platform/render_pacing.hpp"
#include "platform/button_prompts.hpp"
#include "platform/native_ai.hpp"
#include "platform/native_input.hpp"
#include "platform/native_lifecycle.hpp"
#include "platform/native_system.hpp"
#include "platform/native_video.hpp"
#include "platform/overlay.hpp"
#include "platform/port_options.hpp"
#include "platform/sdl_audio_output.hpp"
#include "platform/sdl_input.hpp"
#include "application/test_mode.hpp"
#include "starlet/host/quit.hpp"
#include <GLES3/gl31.h>
#include <SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <link.h>
#include <stdexcept>
#include <string>
#include <ucontext.h>
#include <unistd.h>
#undef gx

void petari_main();

extern const char galaxy_version[];

namespace {
using namespace galaxy;

// A fatal signal logs where it happened as offsets into each module, with the
// executable's build ID, so a player's log.txt maps onto the unstripped build.
char build_id[41];

void write_text(const char* text) { (void)!write(STDERR_FILENO, text, std::strlen(text)); }

void write_hex(std::uintptr_t value) {
    char digits[17];
    int n = 16;
    digits[n] = 0;
    do digits[--n] = "0123456789abcdef"[value & 15]; while (value >>= 4);
    write_text(digits + n);
}

void write_frame(const char* label, std::uintptr_t address) {
    write_text(label);
    Dl_info module{};
    if (dladdr(reinterpret_cast<void*>(address), &module) && module.dli_fname) {
        const char* name = std::strrchr(module.dli_fname, '/');
        write_text(name ? name + 1 : module.dli_fname);
        write_text("+0x");
        write_hex(address - reinterpret_cast<std::uintptr_t>(module.dli_fbase));
    } else {
        write_text("0x");
        write_hex(address);
    }
    write_text("\n");
}

void fatal_signal(int signal, siginfo_t* info, void* context) {
    const char number[] = {char('0' + signal / 10 % 10), char('0' + signal % 10), 0};
    write_text("galaxy: fatal signal ");
    write_text(number[0] == '0' ? number + 1 : number);
    write_text(" at 0x");
    write_hex(reinterpret_cast<std::uintptr_t>(info->si_addr));
    write_text(", build ");
    write_text(build_id);
    write_text("\n");
    const auto& registers = static_cast<ucontext_t*>(context)->uc_mcontext;
#if defined(__aarch64__)
    write_frame("  pc ", registers.pc);
    write_frame("  lr ", registers.regs[30]);
#elif defined(__x86_64__)
    write_frame("  pc ", static_cast<std::uintptr_t>(registers.gregs[REG_RIP]));
#endif
    void* frames[32];
    const int count = backtrace(frames, 32);
    for (int i = 0; i < count; ++i) write_frame("  at ", reinterpret_cast<std::uintptr_t>(frames[i]));
    // SA_RESETHAND restored the default action, so the launcher still sees the signal.
    raise(signal);
}

// Before the executable's other static constructors, so a crash in them is reported too.
__attribute__((constructor(101))) void report_fatal_signals() {
    dl_iterate_phdr([](dl_phdr_info* module, std::size_t, void*) {
        for (int i = 0; i < module->dlpi_phnum; ++i) {
            const auto& header = module->dlpi_phdr[i];
            if (header.p_type != PT_NOTE) continue;
            auto* note = reinterpret_cast<const unsigned char*>(module->dlpi_addr + header.p_vaddr);
            const auto* end = note + header.p_memsz;
            while (note + sizeof(ElfW(Nhdr)) <= end) {
                const auto* entry = reinterpret_cast<const ElfW(Nhdr)*>(note);
                const auto* desc = note + sizeof(*entry) + ((entry->n_namesz + 3) & ~3u);
                if (entry->n_type == NT_GNU_BUILD_ID && entry->n_namesz == 4 && !std::memcmp(note + sizeof(*entry), "GNU", 4))
                    for (unsigned j = 0; j < entry->n_descsz && j < 20; ++j)
                        std::snprintf(build_id + 2 * j, 3, "%02x", desc[j]);
                note = desc + ((entry->n_descsz + 3) & ~3u);
            }
        }
        return 1;  // The executable comes first.
    }, nullptr);
    void* warm[1];
    backtrace(warm, 1);  // Loads the unwinder now rather than inside the handler.
    static char alternate[65536];
    stack_t stack{};
    stack.ss_sp = alternate;
    stack.ss_size = sizeof(alternate);
    sigaltstack(&stack, nullptr);
    struct sigaction action{};
    action.sa_sigaction = fatal_signal;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    for (int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(signal, &action, nullptr);
}

class DrawSink final : public starlet::gx::CommandSink {
public:
    explicit DrawSink(starlet::gx::GlesRenderer& renderer) : renderer_(renderer) {}
    bool draw(const starlet::gx::State& state, const starlet::gx::Draw& draw, starlet::gx::MemoryReader& memory) override {
        compat::HostAllocationScope host;
        renderer_.draw_direct(state, draw, memory, starlet::gx::TextureCmprModel::gx_candidate_v1);
        return true;
    }
    // Draw-done, token and copy-execute writes only get here from raw display
    // lists. Their effects are implemented behind the SDK calls alone.
    bool bp_write(const starlet::gx::State&, std::uint8_t address, std::uint32_t) override {
        return address != 0x45 && address != 0x47 && address != 0x48 && address != 0x52;
    }
    bool invalidate_vertices() override { return true; }
private:
    starlet::gx::GlesRenderer& renderer_;
};

// Retraces run on the game thread; presentation is queued behind the frame's GX
// work on the decode thread, and the renderer's submission thread swaps.
// Audio stutters leave no trace in the firmware's logs on most setups, so log.txt
// notes new ones about every ten seconds and the totals on exit.
class AudioReport {
public:
    explicit AudioReport(const platform::SdlAudioOutput& output) : output_(output) {}
    ~AudioReport() { report(true); }
    void retrace() {
        if (++retraces_ % 600 == 0) report(false);
    }
private:
    void report(bool final) {
        const auto ai = platform::native_ai_stats();
        const auto device = output_.stats();
        const auto late = device.underruns;
        if (!final && ai.repeats == repeats_ && late == late_) return;
        std::printf("audio%s: %llu repeated buffers (game audio late), %llu device underruns, %llu waits (%llu ms), "
                    "%u-frame device buffer\n",
                    final ? " totals" : "", static_cast<unsigned long long>(ai.repeats),
                    static_cast<unsigned long long>(late), static_cast<unsigned long long>(ai.waits),
                    static_cast<unsigned long long>(ai.wait_us / 1000), device.device_frames);
        repeats_ = ai.repeats;
        late_ = late;
    }
    const platform::SdlAudioOutput& output_;
    unsigned retraces_ = 0;
    std::uint64_t repeats_ = 0, late_ = 0;
};

class Video final : public platform::VideoBackend {
public:
    Video(SDL_Window* window, starlet::gx::GlesRenderer& renderer, AudioReport& audio)
        : window_(window), renderer_(renderer), audio_(audio) {}
    void attach(gx::NativeGx& context) { context_ = &context; }
#ifdef GALAXY_TEST_STAGE
    std::uint64_t monotonic_ns() override { return application::test::active() ? application::test::now_ns() : VideoBackend::monotonic_ns(); }
    void before_wait() override {
        if (!application::test::active()) return;
        if (context_ && application::test::drains()) context_->drain();
        application::test::settle();
    }
    void wait_until_ns(std::uint64_t target) override { application::test::active() ? application::test::advance(target) : VideoBackend::wait_until_ns(target); }
#endif
    void retrace(const platform::VideoOutput& output) override {
        compat::HostAllocationScope host;
        // The frontend's SIGTERM, or SDL_QUIT: leave like the HOME menu's exit does.
        starlet::host::poll_events(platform::overlay::handle_event);
        if (starlet::host::quit_requested()) throw platform::ApplicationExit(platform::ExitReason::frontend);
        if (!context_) throw std::logic_error("retrace before the GX worker started");
        audio_.retrace();
        context_->post([this, output] {
            compat::HostAllocationScope host;
            int width = 0, height = 0;
            SDL_GL_GetDrawableSize(window_, &width, &height);
            const bool black = !output.configured || output.black;
            starlet::gx::FramebufferView frame;
            if (!black) frame = context_->framebuffer(output.framebuffer);
            renderer_.present_framebuffer(frame, width, height, black);
        });
    }
private:
    SDL_Window* window_;
    starlet::gx::GlesRenderer& renderer_;
    AudioReport& audio_;
    gx::NativeGx* context_ = nullptr;
};

struct Display {
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    Display() {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER))
            throw std::runtime_error(SDL_GetError());
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        // The native mode: a requested 640x480 mode is emulated and rescaled on compositors.
        window = SDL_CreateWindow("Super Mario Galaxy", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 0, 0,
                                  SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
        if (window) gl = SDL_GL_CreateContext(window);
        if (!gl) {
            const std::string error = SDL_GetError();
            release();
            throw std::runtime_error(error);
        }
        // SDL's default of 0 flips mid-scanout on KMS, so a frame shows torn across a line.
        if (SDL_GL_SetSwapInterval(1) != 0) std::printf("Display: no vsync (%s)\n", SDL_GetError());
    }
    ~Display() { release(); }
    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;
private:
    void release() noexcept {
        if (gl) SDL_GL_DeleteContext(gl);
        if (window) SDL_DestroyWindow(window);
        gl = nullptr;
        window = nullptr;
        SDL_Quit();
    }
};

// PortMaster's device_info.txt exports the device's stick count; other launches get two.
unsigned analog_sticks() {
    const char* value = std::getenv("ANALOG_STICKS");
    return value && value[0] >= '0' && value[0] <= '2' && value[1] == 0 ? unsigned(value[0] - '0') : 2;
}

// The picture's shape. Between 4:3 and 16:9 the game uses its 16:9 setting, which Petari patch
// 0205 narrows to `units` across, of 456 down.
struct ScreenShape {
    bool widescreen = false;
    int units = 608;
    int across = 4, down = 3;
};
ScreenShape screen_shape(int width, int height, platform::DisplayChoice choice) {
    using Kind = platform::DisplayChoice::Kind;
    const ScreenShape wide{true, 832, 16, 9};
    // The game's 16:9 setting suits screens wider than the geometric mean of 4:3 and 16:9
    // (5:3, 16:10, 16:9); squarer ones (1:1, 4:3, 3:2) keep 4:3.
    if (choice.kind == Kind::automatic) return std::int64_t(width) * 1000 >= std::int64_t(height) * 1540 ? wide : ScreenShape{};
    if (choice.kind == Kind::fill) choice = {Kind::ratio, width, height};
    const std::int64_t across = choice.width, down = choice.height;
    if (across * 9 >= down * 16) return wide;
    if (across * 3 <= down * 4) return {};
    const int units = int(std::lround(456.0 * double(across) / double(down)));
    if (units <= 608) return {};
    return {true, units, units, 456};
}

// The program list shipped beside the executable.
std::string shipped_program_list() {
    char path[4096];
    const auto size = readlink("/proc/self/exe", path, sizeof path - 1);
    if (size <= 0) return {};
    std::string exe(path, static_cast<std::size_t>(size));
    return exe.substr(0, exe.rfind('/') + 1) + "programs.list";
}

// Builds the listed shaders the cache lacks before the game starts, behind a progress bar
// (first launch, new lists, driver updates): beside the running game, builds stall its
// GL thread on Mali drivers and the audio callback falls behind.
void prepare_programs(starlet::gx::GlesRenderer& renderer, SDL_Window* window) {
    auto s = renderer.program_builder();
    while (s.running && !s.planned) {
        SDL_Delay(10);
        s = renderer.program_builder();
    }
    // A few dozen finish in the background without a pause worth showing.
    if (s.running && s.to_build > 40) {
        std::printf("Preparing %zu shaders\n", s.to_build);
        std::fflush(stdout);
        int width = 0, height = 0;
        SDL_GL_GetDrawableSize(window, &width, &height);
        const int bar_width = width * 3 / 4, bar_height = std::max(height / 40, 4);
        const int x = (width - bar_width) / 2, y = (height - bar_height) / 2;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width, height);
        for (; s.running && !s.lists_done; s = renderer.program_builder()) {
            starlet::host::poll_events(platform::overlay::handle_event);
            if (starlet::host::quit_requested()) throw platform::ApplicationExit(platform::ExitReason::frontend);
            const int done = static_cast<int>(std::int64_t(bar_width) * s.finished / s.to_build);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(x, y, bar_width, bar_height);
            glClearColor(0.25f, 0.25f, 0.25f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (done > 0) {
                glScissor(x, y, done, bar_height);
                glClearColor(1, 1, 1, 1);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            glDisable(GL_SCISSOR_TEST);
            platform::overlay::frame(width, height);
            SDL_GL_SwapWindow(window);
            SDL_Delay(30);
        }
    }
    renderer.build_programs_in_background();
}

platform::ExitReason run(const char* disc, const char* embedded, const char* saves, const char* programs) {
    Display display;
    std::printf("GL renderer: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    platform::overlay::init(galaxy_version);
    int width = 0, height = 0;
    SDL_GL_GetDrawableSize(display.window, &width, &height);
    platform::load_settings(saves);
    auto options = platform::load_port_options(saves, platform::swap_right_buttons());
    // For development: the same values as display= in options.txt.
    if (const char* forced = std::getenv("GALAXY_ASPECT"); forced && !platform::parse_display(forced, options.display))
        std::printf("GALAXY_ASPECT ignored: %s\n", forced);
    const auto shape = screen_shape(width, height, options.display);
    if (shape.units == 608 || shape.units == 832) std::printf("Display: %dx%d, %s\n", width, height, shape.widescreen ? "16:9" : "4:3");
    else std::printf("Display: %dx%d, widescreen narrowed to %d:456\n", width, height, shape.units);
    std::printf("Controls: %s\n", platform::describe(options.controls).c_str());
    platform::set_widescreen(shape.widescreen);
    if (shape.widescreen) platform::set_wide_screen_width(shape.units);
    platform::find_languages(disc);
    std::printf("Language: %s\n", platform::language_folder());
    platform::overlay::open_second_screen(disc, shape.across, shape.down);
    std::printf("Star Bit reach: %d\n", platform::star_bit_reach());
    starlet::gx::GlesLimits limits;
    limits.aspect_width = shape.across;
    limits.aspect_height = shape.down;
    limits.direct.shading = starlet::gx::DirectShading::fast;
    limits.direct.program_cache = programs;
#ifdef GALAXY_TEST_STAGE
    // Draws wait for their programs: how long a compile takes must not show in the pictures.
    if (application::test::active()) limits.direct.background_programs = false;
#endif
    // This device's own list first: what its player has already reached.
    limits.direct.program_lists = {std::string(programs) + "/programs.list", shipped_program_list()};
    starlet::gx::GlesRenderer renderer(limits);
    prepare_programs(renderer, display.window);
    platform::SdlAudioOutput audio;
#ifdef GALAXY_TEST_STAGE
    platform::NativeAiBinding audio_binding(application::test::active() ? application::test::audio() : static_cast<platform::AudioBackend&>(audio));
#else
    platform::NativeAiBinding audio_binding(audio);
#endif
    platform::SdlInput input(analog_sticks(), options.controls, platform::swap_left_buttons());
    platform::set_prompt_sticks(input.analog_sticks());
    platform::set_prompt_controls(options.controls);
#ifdef GALAXY_TEST_STAGE
    platform::NativeInputBinding input_binding(application::test::active() ? application::test::input() : static_cast<platform::InputBackend&>(input));
#else
    platform::NativeInputBinding input_binding(input);
#endif
    DrawSink sink(renderer);
    AudioReport audio_report(audio);
    Video video(display.window, renderer, audio_report);
    application::NativeBoot boot(disc, embedded, video, saves);
    gx::NativeLimits native_limits;
    // DrawSink hands every draw to the direct renderer, which draws merged primitive runs.
    native_limits.decoder.merge_primitives = true;
    gx::NativeGx context(sink, native_limits, &renderer, &renderer, &renderer, &renderer, &renderer);
    context.forgive_bad_sources();
    gx::NativeGxBinding binding(context);
    context.set_bloom_backend(&renderer);
    context.set_pass_backend(&renderer);
    // A picture that refreshes the bloom takes longer than one that repeats it: with a second one
    // queued, the GPU evens them out instead of missing a retrace.
    renderer.set_frames_in_flight(2);
    // At a picture per retrace an effect that is a sixtieth of a second old is not seen.
    context.set_effect_reuse([] { return platform::main_render_pacer().consecutive_draws(); });
    compat::HeapAllocationScope allocation(nullptr);
    {
        compat::HostAllocationScope host;
        SDL_GL_MakeCurrent(display.window, nullptr);
        renderer.set_swap([&display] {
            int width = 0, height = 0;
            SDL_GL_GetDrawableSize(display.window, &width, &height);
#ifdef GALAXY_TEST_STAGE
            application::test::picture(width, height);
#endif
            platform::overlay::frame(width, height);
            SDL_GL_SwapWindow(display.window);
        });
        context.start_worker(
            [&] {
                renderer.adopt_thread();
                renderer.start_submission([] {}, [&display] { SDL_GL_MakeCurrent(display.window, display.gl); },
                                          [&display] { SDL_GL_MakeCurrent(display.window, nullptr); });
            },
            [&renderer] { renderer.stop_submission(); });
    }
    // The renderer must own the context again before it is destroyed.
    struct Worker {
        gx::NativeGx& context;
        starlet::gx::GlesRenderer& renderer;
        const Display& display;
        ~Worker() {
            try { context.stop_worker(); } catch (...) {}
            SDL_GL_MakeCurrent(display.window, display.gl);
            renderer.adopt_thread();
            platform::overlay::shutdown();
        }
    } worker{context, renderer, display};
    video.attach(context);
    try {
        petari_main();
    } catch (const platform::ApplicationExit& exit) {
        return exit.reason;
    } catch (const std::exception& error) {
        // The message may sit in a game arena that unwinding out of here releases.
        compat::HostAllocationScope host;
        throw std::runtime_error(error.what());
    }
    throw std::logic_error("the game returned without an exit request");
}
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s GAMEDATA EMBEDDED SAVES SHADER_CACHE\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("Super Mario Galaxy port %s, build %s\n", galaxy_version, build_id);
    // Before SDL_Init, so SDL leaves SIGTERM to Starlet. A game stalled in a load or shader build
    // still exits within the frontend's second; saves are renamed into place, so none is torn.
    starlet::host::install_quit_signals();
    starlet::host::exit_after_quit(std::chrono::milliseconds(800));
#ifdef GALAXY_TEST_STAGE
    galaxy::application::test::start();
#endif
    int status = 0;
    try {
        if (run(argv[1], argv[2], argv[3], argv[4]) == platform::ExitReason::restart) {
            execv("/proc/self/exe", argv);
            std::perror("restart");
            status = 1;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "galaxy: %s\n", error.what());
        status = 1;
    }
    // Petari's static objects still point into the released game arenas. The
    // console never destroys them, so neither does this process.
    std::fflush(nullptr);
    std::_Exit(status);
}
