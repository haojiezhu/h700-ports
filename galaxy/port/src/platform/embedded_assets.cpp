#include "platform/embedded_assets.hpp"
#include "assets/bcsv.hpp"
#include "assets/rarc.hpp"
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace galaxy::platform {
namespace {
std::atomic<const EmbeddedAssets*> active{nullptr};
struct Descriptor {
    int value;
    ~Descriptor() { if (value >= 0) close(value); }
};
void read_asset(int directory, const char* name, void* output, std::size_t size) {
    Descriptor file{openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    if (file.value < 0) throw assets::AssetError(std::string("cannot open embedded asset: ") + name);
    struct stat info{};
    if (fstat(file.value, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) != size)
        throw assets::AssetError(std::string("incorrect embedded asset size: ") + name);
    std::size_t offset = 0;
    while (offset < size) {
        const auto count = read(file.value, static_cast<std::uint8_t*>(output) + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw assets::AssetError(std::string("incomplete embedded asset: ") + name);
        offset += static_cast<std::size_t>(count);
    }
}
}

EmbeddedAssets::EmbeddedAssets(const char* directory) {
    if (!directory) throw assets::AssetError("missing embedded asset directory");
    Descriptor root{open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
    if (root.value < 0) throw assets::AssetError("cannot open embedded asset directory");
    read_asset(root.value, "StoryProgressTable.bcsv", story_.data(), story_.size());
    read_asset(root.value, "GalaxyInfoTable.bcsv", galaxy_.data(), galaxy_.size());
    read_asset(root.value, "ErrorMessageArchive.arc", error_.data(), error_.size());
    const assets::BcsvView story(get(EmbeddedAsset::story_progress));
    const assets::BcsvView galaxy(get(EmbeddedAsset::galaxy_info));
    const assets::RarcView error(get(EmbeddedAsset::error_messages));
    if (story.row_count() != 14 || story.fields().size() != 2 ||
        galaxy.row_count() != 55 || galaxy.fields().size() != 7)
        throw assets::AssetError("embedded tables do not match the pinned game contract");
}

EmbeddedAssets::~EmbeddedAssets() {
    if (active.load(std::memory_order_acquire) == this) {
        std::fputs("Embedded assets destroyed while active\n", stderr);
        std::abort();
    }
}

assets::ByteView EmbeddedAssets::get(EmbeddedAsset asset) const {
    switch (asset) {
    case EmbeddedAsset::story_progress: return {story_.data(), story_.size()};
    case EmbeddedAsset::galaxy_info: return {galaxy_.data(), galaxy_.size()};
    case EmbeddedAsset::error_messages: return {error_.data(), error_.size()};
    }
    throw assets::AssetError("unknown embedded asset");
}

void start_embedded_assets(const EmbeddedAssets& assets) {
    const EmbeddedAssets* expected = nullptr;
    if (!active.compare_exchange_strong(expected, &assets, std::memory_order_release, std::memory_order_relaxed))
        throw std::logic_error("embedded assets already active");
}

void stop_embedded_assets() { active.store(nullptr, std::memory_order_release); }

assets::ByteView embedded_asset(EmbeddedAsset asset) {
    const auto* assets = active.load(std::memory_order_acquire);
    if (!assets) throw std::logic_error("embedded assets must be started before game initialization");
    return assets->get(asset);
}

} // namespace galaxy::platform
