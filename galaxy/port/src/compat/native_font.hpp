#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <nw4r/ut/fontResourceFormat.h>
#include <vector>
#include <JSystem/JKernel/JKRDisposer.hpp>
#undef gx
namespace galaxy::gx { class NativeSource; }

namespace galaxy::compat {

// Copies of ResFont share this metadata; neither attachment owns the source
// bytes.
class NativeFontData : public JKRDisposer {
  public:
    NativeFontData(const void* resource, std::size_t size);
    NativeFontData(const NativeFontData&) = delete;
    NativeFontData& operator=(const NativeFontData&) = delete;
    std::uint32_t retain_texture_source() const;
    nw4r::ut::FontInformation* information() noexcept { return &information_; }

  private:
    const void* sheets_ = nullptr;
    std::size_t sheet_bytes_ = 0;
    mutable std::uint64_t sheet_registry_id_ = 0;
    mutable std::shared_ptr<const gx::NativeSource> sheet_source_;
    nw4r::ut::FontInformation information_{};
    nw4r::ut::FontTextureGlyph glyphs_{};
    std::vector<nw4r::ut::FontWidth> widths_;
    std::vector<std::vector<nw4r::ut::CharWidths>> width_values_;
    std::vector<nw4r::ut::FontCodeMap> maps_;
    std::vector<std::vector<std::uint16_t>> map_words_;
};

std::shared_ptr<NativeFontData> attach_native_font(const void* resource, std::size_t size);

} // namespace galaxy::compat
