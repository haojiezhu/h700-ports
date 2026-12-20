#include "graphics/native_timg.hpp"
#include "graphics/native_gx_texture.h"
#include <JSystem/JUtility/JUTTexture.hpp>
#include <cstdint>
#include <stdexcept>
#undef gx

static_assert(sizeof(ResTIMG) == 32);
namespace galaxy::compat {
namespace {
constexpr std::uint32_t reference_tag = 0x80000000;
unsigned char* resolve(const ResTIMG* header, std::uint32_t offset) {
    if (offset & reference_tag)
        return static_cast<unsigned char*>(galaxy_gx_texture_pointer(offset & ~reference_tag, 1));
    return reinterpret_cast<unsigned char*>(const_cast<ResTIMG*>(header)) + offset;
}
}
unsigned char* timg_image(const ResTIMG* header) {
    return header ? resolve(header, header->mImageDataOffset ? header->mImageDataOffset : sizeof(ResTIMG)) : nullptr;
}
unsigned char* timg_palette(const ResTIMG* header) {
    return header && header->mPaletteNum ? resolve(header, header->mPaletteDataOffset) : nullptr;
}
void copy_timg_reference(ResTIMG& destination, const ResTIMG& source) {
    const auto image = galaxy_gx_texture_address(timg_image(&source), 1);
    const auto palette = source.mPaletteNum ? galaxy_gx_texture_address(timg_palette(&source), 1) : 0;
    if (!image || (source.mPaletteNum && !palette))
        throw std::invalid_argument("texture relocation requires live canonical sources");
    auto copy = source;
    copy.mImageDataOffset = reference_tag | image;
    copy.mPaletteDataOffset = source.mPaletteNum ? reference_tag | palette : 0;
    destination = copy;
}
}
