#include "platform/second_screen_status.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

namespace galaxy::platform::second_screen {
namespace {
// A touch that lifts within 300 ms having moved under 4% of the screen is a tap.
constexpr std::uint64_t tap_time_ns = 300000000;
constexpr float tap_travel = .04f;

std::atomic<void (*)()> listener{nullptr};
std::mutex lock;
Status latest;
bool valid = false;
std::uint64_t published_ns = 0;

Touch finger;
float start_x = 0, start_y = 0;
std::uint64_t start_ns = 0;

std::uint64_t steady_ns() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void notify() {
    if (const auto changed = listener.load()) changed();
}
}

bool Status::operator==(const Status& other) const noexcept {
    const auto same = [](const char16_t* a, const char16_t* b, unsigned units) {
        return std::memcmp(a, b, units * sizeof *a) == 0;
    };
    return luigi == other.luigi && hide_scenario == other.hide_scenario && stars == other.stars &&
           lives == other.lives && coins == other.coins && star_bits == other.star_bits &&
           star_shadows == other.star_shadows && star_pictures == other.star_pictures &&
           star_frame == other.star_frame && same(title, other.title, name_units) &&
           same(scenario, other.scenario, name_units) && same(star_label, other.star_label, label_units) &&
           same(player_label, other.player_label, label_units) && same(coin_label, other.coin_label, label_units) &&
           same(piece_label, other.piece_label, label_units) && missions == other.missions &&
           mission_owned == other.mission_owned && mission_current == other.mission_current &&
           purple_coins == other.purple_coins && same(mission_names[0], other.mission_names[0], mission_slots * name_units);
}

bool wanted() noexcept { return listener.load() != nullptr; }

void open(void (*changed)()) noexcept { listener.store(changed); }

void publish(const Status& status) noexcept {
    // The title and file select run in GameScene too, with no galaxy name; they leave the screen empty.
    if (status.title[0] == 0) return;
    bool changed;
    {
        std::lock_guard<std::mutex> guard(lock);
        published_ns = steady_ns();
        changed = !valid || !(latest == status);
        if (changed) latest = status;
        valid = true;
    }
    if (changed) notify();
}

bool current(Status& status) noexcept {
    std::lock_guard<std::mutex> guard(lock);
    if (valid) status = latest;
    return valid;
}

void expire(std::uint64_t max_age_ns) noexcept {
    {
        std::lock_guard<std::mutex> guard(lock);
        if (!valid || steady_ns() < published_ns + max_age_ns) return;
        valid = false;
    }
    notify();
}

void touch(bool down, float x, float y) noexcept {
    const auto time_ns = steady_ns();
    std::lock_guard<std::mutex> guard(lock);
    if (down && !finger.down) {
        ++finger.downs;
        start_x = x; start_y = y; start_ns = time_ns;
    }
    if (!down && finger.down && time_ns - start_ns < tap_time_ns && std::hypot(x - start_x, y - start_y) < tap_travel)
        ++finger.taps;
    finger.down = down; finger.x = x; finger.y = y;
}

Touch touch_state() noexcept {
    std::lock_guard<std::mutex> guard(lock);
    return finger;
}
}
