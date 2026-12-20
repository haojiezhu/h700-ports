// Device modules and their host-side hooks.
#pragma once

#include "starlet/ios/ios.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace gcrt {

// Called on the guest thread when a display interrupt fires: physical address of the
// top-field framebuffer, and a running field count.
using RetraceHook = std::function<void(std::uint32_t framebuffer, std::uint64_t field)>;
// retrace_wait: the game's retrace wait site, or 0 (see vi.cpp).
void vi_init(RetraceHook, std::uint32_t retrace_wait = 0);
std::uint32_t vi_framebuffer();
bool vi_enabled();

// Controller state for one port, in the bit layout the SI returns.
struct PadState {
    bool connected = false;
    std::uint16_t buttons = 0;       // GC order: bit 0 left ... bit 12 start (see si.cpp)
    std::uint8_t stick_x = 128, stick_y = 128, cstick_x = 128, cstick_y = 128;
    std::uint8_t trigger_l = 0, trigger_r = 0;
};
using PadSource = std::function<PadState(int port)>;
void si_init(PadSource);

// Wii: one Wii Remote with no extension, as starlet::ios emulates it.
namespace remote = starlet::ios::remote;
using RemoteState = starlet::ios::Remote;
using RemoteSource = std::function<RemoteState(int remote)>;
// A pad standing in for a remote. Upright: d-pad or stick, A, B, X 1, Y 2, Start +, Z -, L Home,
// R shakes. Sideways (the d-pad on the left): d-pad or stick turned with it, A 2, B or Y 1,
// Start +, Z -, L A, X or R shakes.
enum class RemoteHold { upright, sideways };
RemoteState remote_from_pad(const PadState&, RemoteHold);

// The disc image the drive reads: di_open opens it, di_init maps the drive's registers.
bool di_open(const std::string& image_path, std::string& error);
void di_init();
bool disc_read(std::uint64_t offset, void* destination, std::size_t size);
// Whether the image opened by di_open is a Wii disc (RVZ or WIA: an ISO keeps it encrypted).
bool disc_is_wii();
std::uint64_t disc_size();
// Wii: bytes of the DATA partition, decrypted, from its boot.bin.
bool partition_read(std::uint64_t offset, void* destination, std::size_t size);
// The image di_open opened, and on Wii its DATA partition; null before.
starlet::disc::DiscImage* disc_image();
starlet::disc::GameVolume* disc_volume();

// Memory card A in Dolphin's GCI folder for the game's region under saves (empty: no card),
// slot B empty, and the IPL/RTC/SRAM chip. A memcard-a.raw image in saves, the earlier
// format, is imported into the folder once and kept as memcard-a.raw.imported.
void exi_init(const std::string& saves, char game_region);
// Writes card images with unsaved changes now (they are otherwise written shortly after
// the last change).
void memory_cards_flush();

// DSP mailboxes and microcode, ARAM DMA and the audio interface.
using AudioSink = std::function<void(const std::int16_t* stereo, std::size_t frames, unsigned rate)>;
void dsp_init(AudioSink);

} // namespace gcrt
