#include "platform/overlay.hpp"
#ifdef PORT_HAS_OVERLAY
#include "platform/second_screen_status.hpp"
#include "platform/second_screen_view.hpp"
#include <SDL.h>
#include <spo.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace galaxy::platform::overlay {
namespace {
std::mutex lock;
bool running = false, save_failed = false;
std::atomic<bool> home_requested{false};
std::string config_path;
std::unique_ptr<second_screen::View> screen_view;
std::uint32_t touch_finger = 0;
bool touch_tracked = false;
// Touch on the game window, mapped into the game image (letterboxed or pillarboxed).
std::uint32_t game_window = 0;
int image_across = 4, image_down = 3;
SDL_FingerID game_finger = 0;
bool game_tracked = false;
// SDL_TouchFingerEvent gained windowID in 2.0.12; the build's headers predate it, the devices' SDL has it.
struct FingerEvent {
    Uint32 type, timestamp;
    SDL_TouchID touchId;
    SDL_FingerID fingerId;
    float x, y, dx, dy, pressure;
    Uint32 windowID;
};
// A status nobody republished for a second belongs to a scene that has ended.
constexpr std::uint64_t status_lifetime_ns = 1000000000;

void* resolve(const char* name, void*) { return SDL_GL_GetProcAddress(name); }

void ask_for_home(spo_id, void*) { home_requested.store(true); }

// The port's folder holds the executable, and the launcher starts in it too.
std::string game_directory() {
    char path[4096];
    const auto size = readlink("/proc/self/exe", path, sizeof path - 1);
    if (size <= 0) return ".";
    std::string exe(path, static_cast<std::size_t>(size));
    const auto slash = exe.rfind('/');
    return slash == std::string::npos ? "." : exe.substr(0, slash);
}

void draw_screen(const spo_screen_info* info, void*) {
    second_screen::Status status;
    screen_view->draw(info->width, info->height, second_screen::current(status) ? &status : nullptr);
}

// Runs inside spo_handle_sdl_event, under the lock. The first finger down drives the pointer.
void touch_screen(std::uint32_t finger, std::uint32_t phase, float x, float y, void*) {
    if (phase == SPO_TOUCH_DOWN && !touch_tracked) { touch_tracked = true; touch_finger = finger; }
    if (!touch_tracked || finger != touch_finger) return;
    if (phase == SPO_TOUCH_UP) touch_tracked = false;
    second_screen::touch(phase != SPO_TOUCH_UP, std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f));
}

void redraw_screen() { spo_screen_invalidate(); }

void touch_game(const FingerEvent& event) {
    SDL_Window* window = SDL_GetWindowFromID(event.windowID);
    int width = 0, height = 0;
    if (window) SDL_GetWindowSize(window, &width, &height);
    if (width <= 0 || height <= 0) return;
    const float w = float(std::min<long>(width, long(height) * image_across / image_down)), h = w * float(image_down) / float(image_across);
    const float x = (event.x * float(width) - (float(width) - w) / 2) / w, y = (event.y * float(height) - (float(height) - h) / 2) / h;
    if (event.type == SDL_FINGERDOWN && !game_tracked) {
        if (x < 0 || x > 1 || y < 0 || y > 1 || spo_input_captured()) return;
        game_tracked = true;
        game_finger = event.fingerId;
    }
    if (!game_tracked || event.fingerId != game_finger) return;
    if (event.type == SDL_FINGERUP || spo_input_captured()) game_tracked = false;
    second_screen::touch(game_tracked, std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f));
}

void save_if_closed() {
    if (save_failed || spo_menu_is_open() || !spo_config_dirty()) return;
    if (spo_config_save() != SPO_OK) {
        save_failed = true;
        std::printf("Overlay: cannot save %s (error %d)\n", config_path.c_str(), int(spo_last_error()));
    }
}
}

void init(const char* version) {
    std::lock_guard<std::mutex> guard(lock);
    const std::string folder = game_directory() + "/conf";
    mkdir(folder.c_str(), 0755);
    config_path = folder + "/overlay.ini";
    spo_config config = {};
    config.struct_size = sizeof config;
    config.abi_version = SPO_ABI_VERSION;
    config.get_proc_address = resolve;
    config.config_path = config_path.c_str();
    config.port_name = "Super Mario Galaxy";
    config.port_version = version;
    config.port_author = "Producdevity";
    const spo_result result = spo_init(&config);
    if (result != SPO_OK) {
        std::printf("Overlay: disabled, spo_init failed (%d)\n", int(result));
        return;
    }
    spo_id page = 0;
    const spo_page_desc game{sizeof(spo_page_desc), "game", "Game"};
    if (spo_register_page(&game, &page) == SPO_OK) {
        spo_option_desc home = {};
        home.struct_size = sizeof home;
        home.page = page;
        home.type = SPO_ACTION;
        home.key = "home";
        home.label = "HOME menu";
        home.help = "Opens the game's HOME menu (pause, quit) once this menu closes.";
        home.on_action = ask_for_home;
        spo_id id = 0;
        if (spo_register_option(&home, &id) != SPO_OK) std::printf("Overlay: HOME menu action not registered\n");
    }
    running = true;
    std::printf("Overlay: %s, settings in %s\n", spo_version(), config_path.c_str());
}

void open_second_screen(const char* gamedata, int across, int down) {
    std::lock_guard<std::mutex> guard(lock);
    if (!running) return;
    image_across = across;
    image_down = down;
    SDL_version version;
    SDL_GetVersion(&version);
    SDL_Window* window = SDL_GL_GetCurrentWindow();
    if (window && SDL_VERSIONNUM(version.major, version.minor, version.patch) >= SDL_VERSIONNUM(2, 0, 12)) game_window = SDL_GetWindowID(window);
    screen_view = std::make_unique<second_screen::View>(gamedata);
    spo_screen_desc desc = {};
    desc.struct_size = sizeof desc;
    desc.draw = draw_screen;
    desc.touch = touch_screen;
    desc.max_hz = 30;
    const spo_result result = spo_screen_open(&desc);
    if (result != SPO_OK) {
        screen_view.reset();
        if (result != SPO_UNSUPPORTED) std::printf("Second screen: not opened (%d)\n", int(result));
        return;
    }
    second_screen::open(redraw_screen);
    spo_screen_info info = {};
    info.struct_size = sizeof info;
    if (spo_screen_info_get(&info) == SPO_OK) std::printf("Second screen: %ux%u\n", info.width, info.height);
}

bool handle_event(const SDL_Event& event) {
    std::lock_guard<std::mutex> guard(lock);
    if (!running) return false;
    const bool consumed = spo_handle_sdl_event(&event) != 0;
    save_if_closed();
    const bool finger = event.type == SDL_FINGERDOWN || event.type == SDL_FINGERUP || event.type == SDL_FINGERMOTION;
    if (finger && screen_view && game_window) {
        const auto& touch = reinterpret_cast<const FingerEvent&>(event);
        if (touch.windowID == game_window) touch_game(touch);
    }
    return consumed;
}

bool captured() {
    std::lock_guard<std::mutex> guard(lock);
    return running && spo_input_captured() != 0;
}

void frame(int width, int height) {
    std::lock_guard<std::mutex> guard(lock);
    if (!running || width <= 0 || height <= 0) return;
    if (screen_view) second_screen::expire(status_lifetime_ns);
    spo_frame(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
}

bool take_home_request() { return home_requested.exchange(false); }

void shutdown() {
    std::lock_guard<std::mutex> guard(lock);
    if (!running) return;
    running = false;
    second_screen::open(nullptr);
    if (spo_config_dirty() && spo_config_save() != SPO_OK) std::printf("Overlay: cannot save %s\n", config_path.c_str());
    spo_shutdown();
    screen_view.reset();
}
}
#endif
