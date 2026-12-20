#pragma once
#include "assets/brlyt.hpp"
#include "assets/brlan.hpp"
#include "assets/tpl.hpp"
#include <memory>
#include <JSystem/JKernel/JKRDisposer.hpp>
#include <nw4r/lyt/resources.h>

namespace nw4r::lyt { class ResourceAccessor; }
namespace galaxy::compat {
class NativeLayoutSources final : public JKRDisposer {
public:
    NativeLayoutSources();
    ~NativeLayoutSources() override;
    void retain(const std::vector<assets::ByteView>&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
std::unique_ptr<NativeLayoutSources> create_native_layout_sources(const void* owner);
void retain_native_layout_sources(std::unique_ptr<NativeLayoutSources>&, const void* owner,
                                 const std::vector<assets::ByteView>&);
struct NativeLayoutData {
    NativeLayoutData(const void*, std::size_t, nw4r::lyt::ResourceAccessor&);
    assets::Brlyt definition;
    std::vector<assets::Tpl> textures;
    std::vector<assets::ByteView> sources;
};
struct NativeAnimationTextures {
    NativeAnimationTextures(const assets::Brlan&, nw4r::lyt::ResourceAccessor&);
    std::vector<assets::Tpl> textures;
    std::vector<assets::ByteView> sources;
};
struct NativeAnimationData {
    NativeAnimationData(const void*, std::size_t);
    assets::Brlan definition;
    nw4r::lyt::res::BinaryFileHeader header{};
    nw4r::lyt::res::AnimationBlock block{};
};
std::unique_ptr<NativeLayoutData> decode_native_layout(const void*, std::size_t, nw4r::lyt::ResourceAccessor&);
std::shared_ptr<const NativeAnimationData> decode_native_animation(const void*, std::size_t);
bool same_animation_source(const NativeAnimationData*, const NativeAnimationData*) noexcept;
} // namespace galaxy::compat
