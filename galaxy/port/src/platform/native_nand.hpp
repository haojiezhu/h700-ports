#pragma once
namespace galaxy::platform {
// Requires an existing application-owned directory and quiescent callers.
void start_native_nand(const char* directory);
void stop_native_nand() noexcept;
}
