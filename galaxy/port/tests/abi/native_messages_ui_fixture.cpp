#include "native_font_fixture.hpp"
#include <Game/Screen/CustomTagProcessor.hpp>
#include <Game/Screen/LayoutCoreUtil.hpp>
#include <Game/System/Language.hpp>
#include <Game/Util/EventUtil.hpp>
#include <Game/Util/MessageUtil.hpp>
#include <Game/Util/SoundUtil.hpp>
#include <Game/Util/SystemUtil.hpp>
#include <cstdlib>
#include <cstring>
#include <nw4r/lyt/layout.h>
#include <nw4r/lyt/material.h>
#include <nw4r/lyt/resourceAccessor.h>
#include <nw4r/lyt/textBox.h>
#include <nw4r/ut/ResFont.h>
#include <nw4r/ut/TextWriterBase.h>
#include <stdexcept>

namespace {
std::size_t layout_allocations = 0;
[[noreturn]] void graphics_boundary() {
    throw std::runtime_error("unexpected graphics operation in text lifecycle fixture");
}
} // namespace
namespace nw4r::lyt {
namespace detail {
PaneBase::PaneBase() = default;
PaneBase::~PaneBase() = default;
} // namespace detail
Pane::Pane(const res::Pane*) : mpParent(nullptr), mpMaterial(nullptr) {}
Pane::~Pane() = default;
void Pane::CalculateMtx(const DrawInfo&) { graphics_boundary(); }
void Pane::Draw(const DrawInfo&) { graphics_boundary(); }
void Pane::DrawSelf(const DrawInfo&) { graphics_boundary(); }
void Pane::Animate(u32) { graphics_boundary(); }
void Pane::AnimateSelf(u32) { graphics_boundary(); }
const ut::Color Pane::GetVtxColor(u32) const { graphics_boundary(); }
void Pane::SetVtxColor(u32, ut::Color) { graphics_boundary(); }
u8 Pane::GetColorElement(u32) const { graphics_boundary(); }
void Pane::SetColorElement(u32, u8) { graphics_boundary(); }
u8 Pane::GetVtxColorElement(u32) const { graphics_boundary(); }
void Pane::SetVtxColorElement(u32, u8) { graphics_boundary(); }
Pane* Pane::FindPaneByName(const char*, bool) { graphics_boundary(); }
Material* Pane::FindMaterialByName(const char*, bool) { graphics_boundary(); }
void Pane::BindAnimation(AnimTransform*, bool) { graphics_boundary(); }
void Pane::UnbindAnimation(AnimTransform*, bool) { graphics_boundary(); }
void Pane::UnbindAllAnimation(bool) { graphics_boundary(); }
void Pane::UnbindAnimationSelf(AnimTransform*) { graphics_boundary(); }
AnimationLink* Pane::FindAnimationLinkSelf(AnimTransform*) { graphics_boundary(); }
void Pane::SetAnimationEnable(AnimTransform*, bool, bool) { graphics_boundary(); }
Material* Pane::GetMaterial() const { return mpMaterial; }
void Pane::LoadMtx(const DrawInfo&) { graphics_boundary(); }
const math::VEC2 Pane::GetVtxPos() const { graphics_boundary(); }
Material::Material(const res::Material*, const ResBlockSet&) : mTevCols{}, mbUserAllocated(false) {}
Material::~Material() = default;
bool Material::SetupGX(bool, u8) { graphics_boundary(); }
void Material::BindAnimation(AnimTransform*) { graphics_boundary(); }
void Material::UnbindAnimation(AnimTransform*) { graphics_boundary(); }
void Material::UnbindAllAnimation() { graphics_boundary(); }
void Material::Animate() { graphics_boundary(); }
AnimationLink* Material::FindAnimationLink(AnimTransform*) { graphics_boundary(); }
void Material::SetAnimationEnable(AnimTransform*, bool) { graphics_boundary(); }
ResourceAccessor::ResourceAccessor() = default;
ResourceAccessor::~ResourceAccessor() = default;
ut::Font* ResourceAccessor::GetFont(const char*) { return nullptr; }
namespace { MEMAllocator fixture_allocator{}; }
MEMAllocator* Layout::mspAllocator = &fixture_allocator;
} // namespace nw4r::lyt
extern "C" void* MEMAllocFromAllocator(MEMAllocator*, u32 size) {
    void* memory = std::malloc(size);
    if (memory) ++layout_allocations;
    return memory;
}
extern "C" void MEMFreeToAllocator(MEMAllocator*, void* memory) {
    if (memory) --layout_allocations;
    std::free(memory);
}
namespace nw4r::ut {
CharWriter::CharWriter() { graphics_boundary(); }
CharWriter::~CharWriter() = default;
f32 CharWriter::GetFontWidth() const { graphics_boundary(); }
f32 CharWriter::GetFontHeight() const { graphics_boundary(); }
f32 CharWriter::GetFontAscent() const { graphics_boundary(); }
void CharWriter::SetFontSize(f32, f32) { graphics_boundary(); }
void CharWriter::SetupGX() { graphics_boundary(); }
void CharWriter::UpdateVertexColor() { graphics_boundary(); }
f32 CharWriter::Print(CharCode) { graphics_boundary(); }
void CharWriter::EnableLinearFilter(bool, bool) { graphics_boundary(); }
} // namespace nw4r::ut
namespace MR {
u32 getLanguage() { return LANGUAGE_USENGLISH; }
JAISoundHandle* startSystemSE(const char*, s32, s32) { graphics_boundary(); }
nw4r::ut::Font* getPictureFontNW4R() { graphics_boundary(); }
nw4r::ut::Font* getNumberFontNW4R() { graphics_boundary(); }
} // namespace MR

void exercise_textbox_lifecycle() {
    using namespace nw4r::lyt;
    struct Fonts {
        res::FontList list;
        res::Font font;
        char name[1];
    } fonts{};
    fonts.font.nameStrOffset = sizeof(res::Font);
    struct Materials {
        res::MaterialList list;
        u32 offset;
    } materials{};
    struct Accessor : ResourceAccessor {
        void* GetResource(ResType, const char*, u32*) override { return nullptr; }
    } accessor;
    ResBlockSet resources{nullptr, &fonts.list, &materials.list, &accessor};
    res::TextBox resource{};
    resource.textBufBytes = 128;
    TextBox box(&resource, resources);
    CustomTagProcessor processor(&box);
    box.SetTagProcessor(&processor);
    const PetariChar16 text[] = {u'A', 0x1a, 0x0e07, 0, 0, 0, 0, 0, u'/', 0x1a, 0x0e06, 0, 0, 0, 0, 0, 0};
    auto check = [](bool ok) {
        if (!ok)
            std::abort();
    };
    check(box.SetString(text, 0, 16) == 16);
    processor.setArgString(u"あいう", 0);
    processor.setArgNumber(12345, 0);
    check(petari_text_compare(processor.mArgumentBindings.find(box.mTextBuf + 2), u"あいう") == 0);
    check(MR::countMessageChar(box.mTextBuf, &processor.mArgumentBindings) == 10);
    check(box.mTextBuf[4] == 0 && box.mTextBuf[5] == 0 && box.mTextBuf[6] == 0 && box.mTextBuf[7] == 0);
    processor.reset(box.mTextBuf);
    check(processor.mArgumentBindings.find(box.mTextBuf + 2) != nullptr);
    processor.initAlpha(1.0f, 1.0f, 0, 0);
    check(processor.mAlphaCtrl.mCharCount == 10);
    box.SetString(text, 0, 16);
    check(processor.mArgumentBindings.find(box.mTextBuf + 2) == nullptr);
    processor.setArgString(u"é", 0);
    box.SetString(u"Z", 16, 1);
    check(processor.mArgumentBindings.find(box.mTextBuf + 2) == nullptr);
    box.SetString(text, 0, 16);
    processor.setArgString(u"é", 0);
    const PetariChar16 truncated[] = {0x1a, 0x0e07};
    bool rejected = false;
    try {
        box.SetString(truncated, 0, 2);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    check(rejected && box.mTextLen == 0 && box.mTextBuf[0] == 0 &&
          processor.mArgumentBindings.find(box.mTextBuf + 2) == nullptr);
    PetariChar16 repeated[36]{};
    const PetariChar16 string_tag[] = {0x1a, 0x0e07, 0, 0, 0, 0, 0};
    for (int n = 0; n < 5; ++n)
        std::memcpy(repeated + n * 7, string_tag, sizeof(string_tag));
    box.SetString(repeated, 0, 35);
    processor.setArgString(u"bounded", 0);
    for (int n = 0; n < 5; ++n)
        check((processor.mArgumentBindings.find(box.mTextBuf + n * 7 + 1) != nullptr) == (n < 4));
    check(std::memcmp(repeated, box.mTextBuf, sizeof(repeated)) == 0);
    auto* old_tag = box.mTextBuf + 1;
    box.FreeStringBuffer();
    check(processor.mArgumentBindings.find(old_tag) == nullptr);
    box.SetTagProcessor(nullptr);
    struct FontAccessor : ResourceAccessor {
        std::vector<u8> bytes = font_fixture::fixture();
        u32 length = bytes.size();
        void* GetResource(ResType type, const char*, u32* size) override {
            if (type != 'font' || !size) std::abort();
            *size = length;
            return bytes.data();
        }
    } font_accessor;
    resources.pResAccessor = &font_accessor;
    const auto allocations_before = layout_allocations;
    {
        TextBox with_font(&resource, resources);
        check(with_font.mpFont && with_font.mpFont->HasGlyph('A'));
        nw4r::ut::Glyph glyph{};
        with_font.mpFont->GetGlyph(&glyph, 'E');
        check(glyph.pTexture == font_accessor.bytes.data() + 128);
        check(layout_allocations == allocations_before + 3);
    }
    check(layout_allocations == allocations_before);
    --font_accessor.length;
    rejected = false;
    try { TextBox invalid_font(&resource, resources); }
    catch (const std::runtime_error&) { rejected = true; }
    check(rejected && layout_allocations == allocations_before);
}
class GameSystemObjHolder;
namespace MR {
GameSystemObjHolder* getGameSystemObjHolder() { graphics_boundary(); }
} // namespace MR
namespace nw4r::lyt::detail {
const ut::Color MultipleAlpha(const ut::Color, u8) { graphics_boundary(); }
} // namespace nw4r::lyt::detail
extern "C" void GXSetAlphaCompare(GXCompare, u8, GXAlphaOp, GXCompare, u8) { graphics_boundary(); }

void exercise_system_textbox(const PetariChar16* message) {
    using namespace nw4r::lyt;
    struct Fonts {
        res::FontList list;
        res::Font font;
        char name[1];
    } fonts{};
    fonts.font.nameStrOffset = sizeof(res::Font);
    struct Materials {
        res::MaterialList list;
        u32 offset;
    } materials{};
    struct Accessor : ResourceAccessor {
        void* GetResource(ResType, const char*, u32*) override { return nullptr; }
    } accessor;
    ResBlockSet resources{nullptr, &fonts.list, &materials.list, &accessor};
    res::TextBox resource{};
    resource.textBufBytes = 1024;
    TextBox box(&resource, resources);
    CustomTagProcessor processor(&box);
    box.SetTagProcessor(&processor);
    const auto length = LayoutCoreUtil::setTextBoxMessage(&box, message);
    if (galaxy::text::validate_message(box.mTextBuf, box.mTextLen + 1) != length)
        std::abort();
    for (std::size_t at = 0; at < box.mTextLen;) {
        if (box.mTextBuf[at] != 0x1a) {
            ++at;
            continue;
        }
        CustomTagProcessor::ContextType context{nullptr, box.mTextBuf + at + 1, 0, 0, 0};
        MessageEditorMessageTag tag(&context);
        const auto skip = tag.getSkipLength();
        MessageTagSkipTagProcessor skipProcessor;
        skipProcessor.Process(0x1a, &context);
        if (context.str != box.mTextBuf + at + 1 + skip)
            std::abort();
        at += skip + 1;
    }
    box.SetTagProcessor(nullptr);
}

namespace MR {
u32 getRaceBestTime(int) { graphics_boundary(); }
u32 getRaceCurrentTime() { graphics_boundary(); }
} // namespace MR
