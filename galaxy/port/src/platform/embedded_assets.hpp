#pragma once

#include "assets/byte_view.hpp"
#include <array>

namespace galaxy::platform {

enum class EmbeddedAsset { story_progress, galaxy_info, error_messages };

// Construct before game threads start; retain until all borrowers are quiescent.
class EmbeddedAssets {
public:
    explicit EmbeddedAssets(const char* directory);
    ~EmbeddedAssets();
    EmbeddedAssets(const EmbeddedAssets&) = delete;
    EmbeddedAssets& operator=(const EmbeddedAssets&) = delete;
    assets::ByteView get(EmbeddedAsset asset) const;
private:
    std::array<std::uint8_t, 0x1e0> story_{};
    std::array<std::uint8_t, 0xd20> galaxy_{};
    alignas(32) std::array<std::uint8_t, 0x9ac0> error_{};
};

// One bootstrap owner; start/stop require quiescent game and archive consumers.
void start_embedded_assets(const EmbeddedAssets& assets);
void stop_embedded_assets();
assets::ByteView embedded_asset(EmbeddedAsset asset);

} // namespace galaxy::platform
