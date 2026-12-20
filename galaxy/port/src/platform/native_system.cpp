#include "platform/cpu_write_report.hpp"
#include "platform/native_system.hpp"
#include <revolution/sc.h>
#include <revolution/os/OSCache.h>
#include <revolution/base/PPCArch.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <sys/stat.h>

namespace {
std::atomic<bool> widescreen{false};
std::atomic<int> wide_screen_units{832};
std::atomic<int> star_bit_reach{1};
std::atomic<int> pointer_speed{3};
std::atomic<int> language{0}, next_language{0};
std::atomic<unsigned> disc_languages{0b111};
std::atomic<bool> european{false};
constexpr const char* language_folders[2][galaxy::platform::language_count]{
    {"UsEnglish", "UsSpanish", "UsFrench", "UsGerman", "UsItalian"},
    {"EuEnglish", "EuSpanish", "EuFrench", "EuGerman", "EuItalian"},
};
std::atomic<bool> swap_right{false}, swap_left{false};
std::mutex settings_mutex;
std::string settings_path;
void save_settings() {
    std::lock_guard<std::mutex> lock(settings_mutex);
    if (settings_path.empty()) return;
    const auto temporary = settings_path + ".tmp";
    {
        std::ofstream output(temporary, std::ios::trunc);
        output << "star_bit_reach=" << star_bit_reach.load(std::memory_order_relaxed) << '\n';
        output << "pointer_speed=" << pointer_speed.load(std::memory_order_relaxed) << '\n';
        output << "language=" << next_language.load(std::memory_order_relaxed) << '\n';
        if (swap_right.load(std::memory_order_relaxed)) output << "swap_r=1\n";
        if (swap_left.load(std::memory_order_relaxed)) output << "swap_l=1\n";
        if (!output.flush()) {
            std::fprintf(stderr, "Settings: could not write %s\n", temporary.c_str());
            return;
        }
    }
    if (std::rename(temporary.c_str(), settings_path.c_str()) != 0)
        std::fprintf(stderr, "Settings: could not replace %s\n", settings_path.c_str());
}
void cpu_memory_barrier(void* address, u32 bytes) {
    if ((!address && bytes) || bytes > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(address))
        throw std::invalid_argument("invalid native CPU cache span");
    std::atomic_thread_fence(std::memory_order_seq_cst);
}
void cpu_wrote(void* address, u32 bytes) {
    cpu_memory_barrier(address, bytes);
    if (const auto report = galaxy::platform::cpu_write_report.load(std::memory_order_acquire)) report(address, bytes);
}
}
void galaxy::platform::set_widescreen(bool value) { widescreen.store(value, std::memory_order_relaxed); }
void galaxy::platform::set_wide_screen_width(int units) {
    // Wider than the 4:3 screen's 608 units, up to the game's own 16:9.
    if (units <= 608 || units > 832) throw std::invalid_argument("invalid native wide screen width");
    wide_screen_units.store(units, std::memory_order_relaxed);
}
int galaxy::platform::wide_screen_width() { return wide_screen_units.load(std::memory_order_relaxed); }
void galaxy::platform::load_settings(const char* directory) {
    std::lock_guard<std::mutex> lock(settings_mutex);
    settings_path = directory ? std::string(directory) + "/settings.txt" : std::string();
    std::ifstream input(settings_path);
    for (std::string line; std::getline(input, line);) {
        int level = 0;
        if (std::sscanf(line.c_str(), "star_bit_reach=%d", &level) == 1 && level >= 1 && level <= star_bit_reach_levels)
            ::star_bit_reach.store(level, std::memory_order_relaxed);
        if (std::sscanf(line.c_str(), "pointer_speed=%d", &level) == 1 && level >= 1 && level <= pointer_speed_levels)
            ::pointer_speed.store(level, std::memory_order_relaxed);
        int saved = 0;
        if (std::sscanf(line.c_str(), "language=%d", &saved) == 1 && saved >= 0 && saved < language_count) {
            ::language.store(saved, std::memory_order_relaxed);
            ::next_language.store(saved, std::memory_order_relaxed);
        }
        if (line == "swap_r=1") ::swap_right.store(true, std::memory_order_relaxed);
        if (line == "swap_l=1") ::swap_left.store(true, std::memory_order_relaxed);
    }
}
int galaxy::platform::star_bit_reach() { return ::star_bit_reach.load(std::memory_order_relaxed); }
void galaxy::platform::set_star_bit_reach(int level) {
    level = std::clamp(level, 1, star_bit_reach_levels);
    if (::star_bit_reach.exchange(level, std::memory_order_relaxed) != level) save_settings();
}
int galaxy::platform::pointer_speed() { return ::pointer_speed.load(std::memory_order_relaxed); }
void galaxy::platform::set_pointer_speed(int level) {
    level = std::clamp(level, 1, pointer_speed_levels);
    if (::pointer_speed.exchange(level, std::memory_order_relaxed) != level) save_settings();
}
bool galaxy::platform::swap_right_buttons() { return ::swap_right.load(std::memory_order_relaxed); }
bool galaxy::platform::swap_left_buttons() { return ::swap_left.load(std::memory_order_relaxed); }
void galaxy::platform::find_languages(const char* gamedata) {
    const auto present = [&](const char* folder) {
        struct stat info {};
        return ::stat((std::string(gamedata) + "/files/" + folder).c_str(), &info) == 0 && S_ISDIR(info.st_mode);
    };
    const bool found_european = present(language_folders[1][0]);
    unsigned found = 0;
    for (int i = 0; i < language_count; ++i)
        if (present(language_folders[found_european][i])) found |= 1u << i;
    if (!found) return;
    ::european.store(found_european, std::memory_order_relaxed);
    ::disc_languages.store(found, std::memory_order_relaxed);
    if (!(found >> ::language.load(std::memory_order_relaxed) & 1)) ::language.store(0, std::memory_order_relaxed);
    if (!(found >> ::next_language.load(std::memory_order_relaxed) & 1)) ::next_language.store(0, std::memory_order_relaxed);
}
bool galaxy::platform::european_disc() { return ::european.load(std::memory_order_relaxed); }
galaxy::platform::Language galaxy::platform::language_after(Language value) {
    const unsigned found = ::disc_languages.load(std::memory_order_relaxed);
    int next = int(value);
    do next = (next + 1) % language_count;
    while (!(found >> next & 1) && next != int(value));
    return Language(next);
}
const char* galaxy::platform::language_folder() {
    return language_folders[::european.load(std::memory_order_relaxed)][::language.load(std::memory_order_relaxed)];
}
galaxy::platform::Language galaxy::platform::language() { return Language(::language.load(std::memory_order_relaxed)); }
galaxy::platform::Language galaxy::platform::next_language() { return Language(::next_language.load(std::memory_order_relaxed)); }
void galaxy::platform::set_next_language(Language value) {
    if (::next_language.exchange(int(value), std::memory_order_relaxed) != int(value)) save_settings();
}
extern "C" {
u8 SCGetLanguage() {
    constexpr u8 languages[]{SC_LANG_ENGLISH, SC_LANG_SPANISH, SC_LANG_FRENCH, SC_LANG_GERMAN, SC_LANG_ITALIAN};
    return languages[::language.load(std::memory_order_relaxed)];
}
u8 SCGetSoundMode() { return SC_SOUND_MODE_STEREO; }
u8 SCGetAspectRatio() { return widescreen.load(std::memory_order_relaxed) ? SC_ASPECT_RATIO_16x9 : SC_ASPECT_RATIO_4x3; }
u8 SCGetProgressiveMode() { return SC_PROGRESSIVE_MODE_ON; }
u8 SCGetEuRgb60Mode() { return SC_EURGB60_MODE_OFF; }
void DCFlushRange(void* address, u32 bytes) { cpu_wrote(address, bytes); }
void DCStoreRange(void* address, u32 bytes) { cpu_wrote(address, bytes); }
void DCStoreRangeNoSync(void* address, u32 bytes) { cpu_wrote(address, bytes); }
void DCInvalidateRange(void* address, u32 bytes) { cpu_wrote(address, bytes); }
void PPCSync() { std::atomic_thread_fence(std::memory_order_seq_cst); }
}
