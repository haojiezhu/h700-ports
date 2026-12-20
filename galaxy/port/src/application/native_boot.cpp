#include "application/native_boot.hpp"
#include "platform/embedded_assets.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_alarm.hpp"
#include "platform/native_dvd.hpp"
#include "platform/native_nand.hpp"
#include "platform/native_dsp.hpp"
#include "platform/native_ai.hpp"
#include "game/native_home_menu.hpp"
#include "game/native_fatal.hpp"
#include "platform/native_input.hpp"
#include "platform/native_lifecycle.hpp"
#include "platform/native_game_memory.hpp"
#include <Game/System/HeapMemoryWatcher.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace galaxy::application {
namespace {
std::mutex owner_mutex;
bool owned = false;
std::once_flag runtime_once;
struct Owner {
    Owner() {
        std::lock_guard<std::mutex> lock(owner_mutex);
        if (owned) throw std::logic_error("native application already active");
        owned = true;
    }
    ~Owner() { std::lock_guard<std::mutex> lock(owner_mutex); owned = false; }
};
// Anonymous mappings start zeroed and take memory only as pages are touched, so
// the unused part of the console-sized arenas never counts against the device.
struct Arena {
    void* data = nullptr;
    std::size_t size;
    explicit Arena(std::size_t bytes) : size(bytes) {
        data = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (data == MAP_FAILED) throw std::bad_alloc();
    }
    ~Arena() { munmap(data, size); }
};
assets::Bytes read_fst(const std::string& path) {
    struct File { int fd; ~File() { if (fd >= 0) close(fd); } } file{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    struct stat info{};
    if (file.fd < 0 || fstat(file.fd, &info) || !S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > 8 * 1024 * 1024)
        throw assets::AssetError("cannot read bounded disc sys/fst.bin");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.st_size));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = read(file.fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw assets::AssetError("incomplete disc sys/fst.bin");
        offset += static_cast<std::size_t>(count);
    }
    return assets::Bytes(std::move(bytes));
}
std::string disc_path(const char* root, const char* leaf) {
    if (!root || !*root) throw assets::AssetError("missing extracted disc directory");
    return std::string(root) + "/" + leaf;
}
}
struct NativeBoot::Impl {
    Owner owner;
    const std::thread::id thread = std::this_thread::get_id();
    platform::DiscFilesystem disc;
    platform::EmbeddedAssets embedded;
    Arena primary{platform::native_primary_arena_bytes}, secondary{platform::native_secondary_arena_bytes};
    bool arenas = false, assets = false, dvd = false, video = false, lifecycle = false, alarms = false, nand = false;

    Impl(const char* root, const char* embedded_directory, platform::VideoBackend& backend, const char* save_directory)
        : disc(read_fst(disc_path(root, "sys/fst.bin")), disc_path(root, "files").c_str()), embedded(embedded_directory) {
        try {
            std::call_once(runtime_once, [] {
                platform::start_native_clock();
                JKRFileLoader::initializeVolumeList();
            });
            if (!platform::configure_game_arenas(primary.data, primary.size, secondary.data, secondary.size))
                throw std::logic_error("cannot configure native game arenas");
            arenas = true;
            platform::start_native_lifecycle(); lifecycle = true;
            platform::start_embedded_assets(embedded); assets = true;
            platform::start_native_dvd(disc); dvd = true;
            if (save_directory) { platform::start_native_nand(save_directory); nand = true; }
            platform::start_native_alarms(); alarms = true;
            platform::start_native_video(backend); video = true;
        } catch (...) { stop(); throw; }
    }
    void stop() noexcept {
        if (thread != std::this_thread::get_id()) std::abort();
        platform::stop_native_ai();
        if (alarms) { platform::stop_native_alarms(); alarms = false; }
        if (arenas) platform::stop_native_input();
        if (arenas && JKRHeap::sRootHeap) JKRHeap::sRootHeap->destroy();
        if (arenas) { platform::shutdown_native_home_menu(); platform::shutdown_native_dsp(); platform::stop_native_exception_reporting(); }
        if (video) { platform::stop_native_video(); video = false; }
        if (nand) { platform::stop_native_nand(); nand = false; }
        if (dvd) { platform::stop_native_dvd(); dvd = false; }
        if (assets) { platform::stop_embedded_assets(); assets = false; }
        if (lifecycle) { platform::stop_native_lifecycle(); lifecycle = false; }
        if (arenas) {
            if (!platform::release_game_arenas()) std::abort();
            HeapMemoryWatcher::sRootHeapGDDR3 = nullptr;
            arenas = false;
        }
    }
    ~Impl() { stop(); }
};
NativeBoot::NativeBoot(const char* disc, const char* embedded, platform::VideoBackend& backend, const char* save_directory)
    : impl_(std::make_unique<Impl>(disc, embedded, backend, save_directory)) {}
NativeBoot::~NativeBoot() = default;
}
