// Wii hardware and IOS, used when the disc is a Wii disc (gcrt::wii()).
#pragma once

#include "gcrt/devices.hpp"

#include <cstdint>
#include <string>

namespace gcrt {

// After the DOL is loaded: the low-memory globals the system menu and IOS leave, Hollywood's
// registers and IOS. boot_bin is the DATA partition's boot.bin; the NAND is kept in saves/nand.
bool wii_boot(const std::uint8_t* boot_bin, const std::string& saves, RemoteSource remotes, std::string& error);

} // namespace gcrt
