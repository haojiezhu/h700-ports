// The Wii SDK's NAND calls come from starlet::nand. Its header goes first, types only: Petari's
// declares the same functions with its own types and defines the NAND constants as macros.
#define STARLET_SDK_TYPES_ONLY
#include "starlet/nand/nand.hpp"
#undef STARLET_SDK_TYPES_ONLY
#include "platform/native_nand.hpp"
#include "platform/native_threads.hpp"
#include <revolution/nand.h>
#include <revolution/os.h>
#include <cstddef>

namespace {
namespace sdk = starlet::sdk;
static_assert(sizeof(NANDFileInfo) == sizeof(sdk::NANDFileInfo) &&
              offsetof(NANDFileInfo, fileDescriptor) == offsetof(sdk::NANDFileInfo, fileDescriptor) &&
              offsetof(NANDFileInfo, origFd) == offsetof(sdk::NANDFileInfo, origFd) &&
              offsetof(NANDFileInfo, accType) == offsetof(sdk::NANDFileInfo, accType) &&
              offsetof(NANDFileInfo, mark) == offsetof(sdk::NANDFileInfo, mark), "Petari's NANDFileInfo matches Starlet's");
static_assert(sizeof(NANDCommandBlock) == sizeof(sdk::NANDCommandBlock) &&
              offsetof(NANDCommandBlock, userData) == offsetof(sdk::NANDCommandBlock, userData), "Petari's NANDCommandBlock matches Starlet's");
static_assert(sizeof(NANDBanner) == sizeof(sdk::NANDBanner) && offsetof(NANDBanner, comment) == offsetof(sdk::NANDBanner, comment),
              "Petari's NANDBanner matches Starlet's");
// Petari's NAND constants are macros, so they are compared through Starlet's types.
static_assert(sizeof(sdk::NANDFileInfo::origPath) == NAND_MAX_PATH, "Petari's NAND_MAX_PATH matches Starlet's");

// Completions are interrupts on the console; the game's callbacks expect them disabled.
void complete(sdk::NANDCallback callback, sdk::s32 result, sdk::NANDCommandBlock* block) {
    const auto enabled = OSDisableInterrupts();
    callback(result, block);
    OSRestoreInterrupts(enabled);
}
}

namespace galaxy::platform {
void start_native_nand(const char* directory) {
    starlet::nand::start(directory, {complete, begin_cancellation_deferral, end_cancellation_deferral});
}
void stop_native_nand() noexcept { starlet::nand::stop(); }
}
