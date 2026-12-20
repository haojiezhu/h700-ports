#pragma once
union SDL_Event;

// The settings menu and performance overlay (sbc-port-overlay), opened by the Guide (Menu) button.
// Every call is a no-op unless the build defines PORT_HAS_OVERLAY. Events arrive on the game
// thread and frames on the GL thread; one mutex serializes the library.
namespace galaxy::platform::overlay {
#ifdef PORT_HAS_OVERLAY
// With the GL context current, before the first presented frame. The game runs without the
// overlay when the library cannot start.
void init(const char* version);
// Feeds an SDL event to the menu; true when the menu consumed it.
bool handle_event(const SDL_Event& event);
// True while the menu is open or draining held buttons: the game sees neutral input.
bool captured();
// After init, with the GL context current: on a device with a second screen it shows the pause
// menu's status, and touch on either screen moves the pointer. gamedata holds
// files/; across:down is the game image's shape inside the game window.
void open_second_screen(const char* gamedata, int across, int down);
// Just before every buffer swap, on the GL thread, with the default framebuffer bound.
void frame(int width, int height);
// True once after the menu asked for the game's HOME menu.
bool take_home_request();
// With the GL context current, before it is destroyed.
void shutdown();
#else
inline void init(const char*) {}
inline bool handle_event(const SDL_Event&) { return false; }
inline bool captured() { return false; }
inline void open_second_screen(const char*, int, int) {}
inline void frame(int, int) {}
inline bool take_home_request() { return false; }
inline void shutdown() {}
#endif
}
