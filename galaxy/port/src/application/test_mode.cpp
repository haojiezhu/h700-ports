#ifdef GALAXY_TEST_STAGE
#include "application/test_mode.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_dsp.hpp"
#include "platform/native_dvd.hpp"
#include "platform/native_threads.hpp"
#include "compat/native_heap.hpp"
#include <Game/LiveActor/AllLiveActorGroup.hpp>
#include <Game/LiveActor/LiveActor.hpp>
#include <Game/LiveActor/Spine.hpp>
#include <Game/Scene/SceneObjHolder.hpp>
#include <Game/Util/SingletonHolder.hpp>
#include <Game/System/GameSystem.hpp>
#include <GLES3/gl31.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace galaxy::application::test {
namespace {
std::FILE* log_file = nullptr;
std::atomic<std::uint64_t> clock_ns{0};
std::atomic<unsigned> steps{0};
unsigned end_step = 0, pictures = 0, shot_every = 0;
std::string shot_directory;

struct Entry { unsigned from, to; std::string name; float value; std::string text; };
std::vector<Entry> script;

std::uint64_t mix(std::uint64_t hash, const void* data, std::size_t size) {
    auto* bytes = static_cast<const unsigned char*>(data);
    for (; size >= 8; bytes += 8, size -= 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes, 8);
        hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
        hash ^= hash >> 29;
    }
    for (; size; ++bytes, --size) hash = (hash ^ *bytes) * 0x100000001b3ull;
    return hash;
}

class Audio final : public platform::AudioBackend {
public:
    void configure(unsigned rate, platform::AudioPull pull, void* context) override { rate_ = rate; pull_ = pull; context_ = context; }
    void close() noexcept override { pull_ = nullptr; }
    void play(std::uint64_t ns) {
        due_ += ns * rate_;
        constexpr unsigned block = 80;
        constexpr std::uint64_t block_ns = block * 1000000000ull;
        while (pull_ && due_ >= block_ns) {
            std::int16_t samples[2 * block];
            pull_(context_, samples, block);
            hash_ = mix(hash_, samples, sizeof samples);
            due_ -= block_ns;
            settle();
        }
        if (!pull_) due_ = 0;
    }
    std::uint64_t hash() const { return hash_; }
private:
    unsigned rate_ = 0;
    platform::AudioPull pull_ = nullptr;
    void* context_ = nullptr;
    std::uint64_t due_ = 0, hash_ = 0;
} audio_backend;

class Input final : public platform::InputBackend {
public:
    std::uint64_t monotonic_ns() override { return now_ns(); }
    WPADFSStatus sample(unsigned channel, std::uint64_t) override {
        WPADFSStatus raw{};
        raw.dev = WPAD_DEV_NOT_FOUND;
        raw.err = WPAD_ERR_NO_CONTROLLER;
        if (channel) return raw;
        raw.dev = WPAD_DEV_FREESTYLE;
        raw.err = WPAD_ERR_NONE;
        raw.accZ = raw.fsAccZ = 100;
        float pointer_x = 0, pointer_y = 0;
        const struct { const char* name; unsigned button; } buttons[]{{"a", WPAD_BUTTON_A}, {"b", WPAD_BUTTON_B},
            {"c", WPAD_BUTTON_C}, {"z", WPAD_BUTTON_Z}, {"plus", WPAD_BUTTON_PLUS}, {"minus", WPAD_BUTTON_MINUS},
            {"home", WPAD_BUTTON_HOME}};
        const unsigned step = steps.load();
        for (const auto& entry : script) {
            if (step < entry.from || step >= entry.to) continue;
            for (const auto& button : buttons) if (entry.name == button.name) raw.button |= button.button;
            if (entry.name == "x") raw.fsStickX = static_cast<s8>(entry.value * 71);
            if (entry.name == "y") raw.fsStickY = static_cast<s8>(entry.value * 71);
            if (entry.name == "px") pointer_x = entry.value;
            if (entry.name == "py") pointer_y = entry.value;
            if (entry.name == "spin") raw.accX = 150;
        }
        // As the SDL backend draws the sensor bar.
        const float height = sensor_height_, scale = 512.f * (.75f - std::abs(height)) / 1.25f;
        const auto x = static_cast<s16>(std::lround(511.5f - pointer_x * scale));
        const auto y = static_cast<s16>(std::lround(383.5f - 512.f * height + pointer_y * scale));
        raw.obj[0] = {static_cast<s16>(x - 102), y, 10, 0};
        raw.obj[1] = {static_cast<s16>(x + 102), y, 10, 1};
        return raw;
    }
    void pointer_sensor_height(unsigned channel, float height) override { if (!channel) sensor_height_ = height; }
private:
    float sensor_height_ = 0;
} input_backend;
}

bool active() { return log_file != nullptr; }
bool drains() { static const bool wanted = std::getenv("GALAXY_TEST_DRAIN") != nullptr; return wanted; }
std::uint64_t now_ns() { return clock_ns.load(std::memory_order_relaxed); }

void start() {
    const char* path = std::getenv("GALAXY_TEST_LOG");
    if (!path || !*path) return;
    log_file = std::fopen(path, "w");
    if (!log_file) { std::perror(path); std::exit(2); }
    setvbuf(log_file, nullptr, _IOLBF, 0);
    clock_ns = 1000000000;
    platform::set_test_clock(&clock_ns);
    platform::settle_after_wakeups(settle);
    if (const char* value = std::getenv("GALAXY_TEST_END")) end_step = static_cast<unsigned>(std::atoi(value));
    if (const char* value = std::getenv("GALAXY_TEST_SHOTS")) {
        char directory[512];
        if (std::sscanf(value, "%511s %u", directory, &shot_every) == 2) shot_directory = directory;
    }
    if (const char* value = std::getenv("GALAXY_TEST_INPUT")) {
        std::FILE* file = std::fopen(value, "r");
        if (!file) { std::perror(value); std::exit(2); }
        char line[256], name[32], text[64];
        while (std::fgets(line, sizeof line, file)) {
            Entry entry{0, 0, {}, 1, {}};
            text[0] = 0;
            if (line[0] == '#' || std::sscanf(line, "%u %u %31s %63s", &entry.from, &entry.to, name, text) < 3) continue;
            entry.name = name;
            entry.text = text;
            if (text[0]) entry.value = std::strtof(text, nullptr);
            script.push_back(entry);
        }
        std::fclose(file);
    }
}

void settle() {
    const auto started = std::chrono::steady_clock::now();
    bool told = false;
    for (;;) {
        // Nothing may have moved between the three looks.
        const auto visits = platform::native_gate_visits();
        if (platform::game_threads_idle() && platform::native_dvd_idle() && platform::native_dsp_idle() &&
            platform::native_gate_visits() == visits) return;
        std::this_thread::sleep_for(std::chrono::microseconds(20));
        if (!told && std::chrono::steady_clock::now() - started > std::chrono::seconds(60)) {
            std::fprintf(stderr, "test mode: the game's threads have not settled for a minute at step %u\n", steps.load());
            told = true;
        }
    }
}

namespace {
// Everything the game's actors decide, as it stands when a step begins.
void log_step(unsigned step) {
    std::uint64_t hash = 0;
    int actors = 0;
    if (SingletonHolder< GameSystem >::get() && MR::isExistSceneObj(SceneObj_AllLiveActorGroup)) {
        const auto* group = MR::getAllLiveActorGroup();
        actors = group->getObjNum();
        for (int i = 0; i < actors; ++i) {
            const LiveActor* actor = group->getActor(i);
            hash = mix(hash, &actor->mPosition, sizeof actor->mPosition);
            hash = mix(hash, &actor->mRotation, sizeof actor->mRotation);
            hash = mix(hash, &actor->mScale, sizeof actor->mScale);
            hash = mix(hash, &actor->mVelocity, sizeof actor->mVelocity);
            hash = mix(hash, &actor->mGravity, sizeof actor->mGravity);
            const int state[2]{actor->mFlag.mIsDead, actor->mFlag.mIsClipped};
            hash = mix(hash, state, sizeof state);
            if (actor->mSpine) hash = mix(hash, &actor->mSpine->mStep, sizeof actor->mSpine->mStep);
        }
    }
    std::fprintf(log_file, "step %u actors %d %016llx sound %016llx\n", step, actors, static_cast<unsigned long long>(hash),
                 static_cast<unsigned long long>(audio_backend.hash()));
}
}

namespace {
// Processor time of each thread, in clock ticks, by name (threads of one name together).
std::map<std::string, long> thread_times() {
    std::map<std::string, long> result;
    for (const auto& task : std::filesystem::directory_iterator("/proc/self/task")) {
        std::FILE* file = std::fopen((task.path() / "stat").c_str(), "r");
        if (!file) continue;
        char text[1024];
        const std::size_t size = std::fread(text, 1, sizeof text - 1, file);
        std::fclose(file);
        text[size] = 0;
        const char *open = std::strchr(text, '('), *close = std::strrchr(text, ')');
        long user = 0, system = 0;
        if (!open || !close || std::sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &user, &system) != 2) continue;
        std::string name(open + 1, close);
        if (task.path().filename() == std::to_string(getpid())) name = "game thread";
        result[name] += user + system;
    }
    return result;
}
std::map<std::string, long> times_before;
constexpr unsigned timed_steps = 600;
void report_times() {
    const double tick_ms = 1000.0 / double(sysconf(_SC_CLK_TCK));
    for (const auto& [name, time] : thread_times()) {
        const double ms = double(time - times_before[name]) * tick_ms / timed_steps;
        if (ms >= .01) std::fprintf(stderr, "test mode: %.2f ms per step in %s\n", ms, name.c_str());
    }
}
}

void advance(std::uint64_t target) {
    compat::HostAllocationScope host;
    const auto now = now_ns();
    if (target <= now) return;
    audio_backend.play(target - now);
    clock_ns = target;
    const unsigned step = ++steps;
    log_step(step);
    for (const auto& entry : script) {
        if (step != entry.from || entry.name != "stage") continue;
        if (const char* path = std::getenv("GALAXY_TEST_STAGE")) {
            if (std::FILE* file = std::fopen(path, "w")) {
                std::fputs(entry.text.c_str(), file);
                std::fclose(file);
            }
        }
    }
    if (end_step && step + timed_steps == end_step) times_before = thread_times();
    if (end_step && step >= end_step) {
        report_times();
        std::fprintf(log_file, "end\n");
        std::fflush(nullptr);
        std::_Exit(0);
    }
}

void picture(int width, int height) {
    if (!active()) return;
    static std::vector<unsigned char> pixels;
    pixels.resize(std::size_t(width) * height * 4);
    // The renderer remembers what it bound.
    GLint framebuffer = 0, buffer = 0, alignment = 4, read = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &buffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &read);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    while (glGetError()) {}
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    if (const GLenum error = glGetError()) std::fprintf(stderr, "test mode: reading the picture failed: %x, read buffer %x\n", error, read);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(buffer));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
    const unsigned number = ++pictures;
    std::fprintf(log_file, "picture %u %016llx\n", number, static_cast<unsigned long long>(mix(0, pixels.data(), pixels.size())));
    if (!shot_every || number % shot_every) return;
    char name[640];
    std::snprintf(name, sizeof name, "%s/%06u.ppm", shot_directory.c_str(), number);
    if (std::FILE* file = std::fopen(name, "wb")) {
        std::fprintf(file, "P6\n%d %d\n255\n", width, height);
        std::vector<unsigned char> row(std::size_t(width) * 3);
        for (int y = height; y-- > 0;) {
            for (int x = 0; x < width; ++x) std::memcpy(&row[x * 3], &pixels[(std::size_t(y) * width + x) * 4], 3);
            std::fwrite(row.data(), 1, row.size(), file);
        }
        std::fclose(file);
    }
}

platform::AudioBackend& audio() { return audio_backend; }
platform::InputBackend& input() { return input_backend; }
}
#endif
