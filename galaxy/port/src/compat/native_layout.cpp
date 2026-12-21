#include "compat/native_layout.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRHeap.hpp>
#include <nw4r/lyt/bounding.h>
#include <nw4r/lyt/group.h>
#include <nw4r/lyt/layout.h>
#include <nw4r/lyt/material.h>
#include <nw4r/lyt/picture.h>
#include <nw4r/lyt/resourceAccessor.h>
#include <nw4r/lyt/textBox.h>
#include <nw4r/lyt/window.h>
#include <nw4r/ut/ResFont.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <new>
#include <type_traits>
#undef gx
#include "graphics/native_gx_sdk.hpp"

namespace galaxy::compat {
struct NativeLayoutSources::Impl {
    std::uint64_t registry_id = 0;
    std::vector<assets::ByteView> spans;
    std::vector<std::shared_ptr<const gx::NativeSource>> leases;
};
NativeLayoutSources::NativeLayoutSources() {
    HostAllocationScope payload;
    impl_ = std::make_unique<Impl>();
}
NativeLayoutSources::~NativeLayoutSources() = default;
void NativeLayoutSources::retain(const std::vector<assets::ByteView>& spans) {
    const auto reg_id = gx::bound_source_registry_id();
    if (reg_id != 0 && impl_->registry_id == reg_id &&
        impl_->spans.size() == spans.size() && impl_->leases.size() == spans.size()) {
        bool same = true;
        for (std::size_t i = 0; i < spans.size(); ++i) {
            if (impl_->spans[i].data() != spans[i].data() || impl_->spans[i].size() != spans[i].size()) {
                same = false;
                break;
            }
        }
        if (same) return;
    }
    HostAllocationScope payload;
    std::vector<std::shared_ptr<const gx::NativeSource>> next;
    next.reserve(spans.size());
    for (const auto span : spans) {
        auto lease = gx::share_bound_source(span.data(), span.size(), gx::SourceEncoding::canonical_big_endian);
        if (!lease) throw std::runtime_error("invalid native layout texture registration");
        next.push_back(std::move(lease));
    }
    impl_->registry_id = gx::bound_source_registry_id();
    impl_->spans = spans;
    impl_->leases = std::move(next);
}
std::unique_ptr<NativeLayoutSources> create_native_layout_sources(const void* owner) {
    auto* heap = JKRHeap::findFromRoot(const_cast<void*>(owner));
    if (!heap) heap = JKRHeap::getCurrentHeap();
    if (!heap) throw std::logic_error("native layout source owner requires a live game heap");
    HeapAllocationScope anchor(heap);
    return std::make_unique<NativeLayoutSources>();
}
void retain_native_layout_sources(std::unique_ptr<NativeLayoutSources>& sources, const void* owner,
                                 const std::vector<assets::ByteView>& spans) {
    if (!sources) sources = create_native_layout_sources(owner);
    sources->retain(spans);
}
NativeLayoutData::NativeLayoutData(const void* data, std::size_t size, nw4r::lyt::ResourceAccessor& accessor)
    : definition(assets::ByteView(data, size)) {
    textures.reserve(definition.textures.size());
    for (const auto& name : definition.textures) {
        u32 bytes = 0; auto* resource = accessor.GetResource('timg', name.c_str(), &bytes);
        if (!resource || !bytes) throw assets::AssetError("missing bounded layout texture");
        textures.emplace_back(assets::ByteView(resource, bytes));
        const auto found = std::find_if(sources.begin(), sources.end(), [resource](auto span) { return span.data() == resource; });
        if (found == sources.end()) sources.emplace_back(resource, bytes);
        else if (found->size() != bytes) throw assets::AssetError("inconsistent layout texture extent");
    }
}
NativeAnimationTextures::NativeAnimationTextures(const assets::Brlan& definition, nw4r::lyt::ResourceAccessor& accessor) {
    textures.reserve(definition.files.size());
    for (const auto& name : definition.files) {
        u32 size=0; auto* data=accessor.GetResource('timg',name.c_str(),&size);
        if (!data || !size) throw assets::AssetError("missing animation texture resource");
        textures.emplace_back(assets::ByteView(data,size));
        if (textures.back().textures.empty()) throw assets::AssetError("empty animation texture palette");
        const auto found=std::find_if(sources.begin(),sources.end(),[data](auto span){return span.data()==data;});
        if (found==sources.end()) sources.emplace_back(data,size);
        else if (found->size()!=size) throw assets::AssetError("conflicting animation texture extent");
    }
}
NativeAnimationData::NativeAnimationData(const void* data, std::size_t size) : definition(assets::ByteView(data, size)) {
    std::memcpy(header.signature, "RLAN", 4); header.byteOrder = 0xfeff;
    header.version = definition.source.be16(6); header.fileSize = size; header.headerSize = 16;
    header.dataBlocks = definition.source.be16(14);
    std::memcpy(block.blockHeader.kind, "pai1", 4);
    block.blockHeader.size = definition.source.be32(definition.animation_offset + 4);
    block.frameSize = definition.frames; block.loop = definition.loop; block.fileNum = definition.files.size(); block.animContNum = definition.contents.size();
}
std::unique_ptr<NativeLayoutData> decode_native_layout(const void* data, std::size_t size, nw4r::lyt::ResourceAccessor& accessor) {
    HostAllocationScope payload;
    return std::make_unique<NativeLayoutData>(data, size, accessor);
}
std::shared_ptr<const NativeAnimationData> decode_native_animation(const void* data, std::size_t size) {
    HostAllocationScope payload;
    return std::make_shared<NativeAnimationData>(data, size);
}
bool same_animation_source(const NativeAnimationData* a, const NativeAnimationData* b) noexcept {
    return a && b && a->definition.source.data() == b->definition.source.data() &&
        a->definition.source.size() == b->definition.source.size() && a->definition.animation_offset == b->definition.animation_offset;
}
} // namespace galaxy::compat

namespace nw4r::lyt {
namespace {
template<class T, class... Args> T* create(Args&&... args) {
    auto* memory = Layout::AllocMemory(sizeof(T)); if (!memory) throw std::bad_alloc();
    try { return new (memory) T(std::forward<Args>(args)...); }
    catch (...) { Layout::FreeMemory(memory); throw; }
}
template<class T, std::size_t N> T bytes(const std::array<std::uint8_t,N>& value) {
    static_assert(sizeof(T) == N && std::is_trivially_copyable_v<T>);
    T output; std::memcpy(&output, value.data(), N); return output;
}
TexSRT srt(const galaxy::assets::LayoutSrt& value) {
    return {math::VEC2(value[0], value[1]), value[2], math::VEC2(value[3], value[4])};
}
void coordinates(detail::TexCoordAry& output, const galaxy::assets::LayoutPane& pane) {
    const auto count = std::min<std::size_t>(pane.coordinates.size(), GX_MAX_TEXCOORD);
    if (!count) return;
    output.Reserve(count); if (output.IsEmpty()) throw std::bad_alloc();
    for (std::size_t i=0; i<count; ++i) for (std::size_t j=0; j<4; ++j)
        output.mData[i][j] = math::VEC2(pane.coordinates[i][2*j], pane.coordinates[i][2*j+1]);
    output.mNum = count;
}
} // namespace
Pane::Pane(const galaxy::assets::LayoutPane& p) {
    Init(); mBasePosition = p.base_position; SetName(p.name.c_str()); SetUserData(p.user_data.c_str());
    mTranslate = math::VEC3(p.translate[0], p.translate[1], p.translate[2]);
    mRotate = math::VEC3(p.rotate[0], p.rotate[1], p.rotate[2]);
    mScale = math::VEC2(p.scale[0], p.scale[1]); mSize = Size(p.size[0], p.size[1]);
    mAlpha = p.alpha; mGlbAlpha = p.alpha; mFlag = p.flags;
}
Picture::Picture(const galaxy::assets::LayoutPane& p, const galaxy::compat::NativeLayoutData& data, ResourceAccessor& accessor) : Pane(p) {
    try {
        for (std::size_t i=0; i<4; ++i) mVtxColors[i] = p.colors[i];
        coordinates(mTexCoordAry, p);
        mpMaterial = create<Material>(data.definition.materials.at(p.material), data, accessor);
    } catch (...) { mTexCoordAry.Free(); throw; }
}
TextBox::TextBox(const galaxy::assets::LayoutPane& p, const galaxy::compat::NativeLayoutData& data, ResourceAccessor& accessor) : Pane(p) {
    Init(0);
    try {
        auto capacity = p.text_buffer_bytes / 2;
        if (capacity > 1) { AllocStringBuffer(capacity-1); if (!mTextBuf) throw std::bad_alloc(); }
        if (!p.text.empty() && mTextBuf) SetString(p.text.data(), 0, p.text.size()-1);
        for (std::size_t i=0; i<2; ++i) mTextColors[i] = p.colors[i];
        mFontSize = Size(p.font_size[0], p.font_size[1]); mTextPosition = p.text_position;
        mBits.textAlignment = p.text_alignment; mCharSpace = p.char_space; mLineSpace = p.line_space;
        const auto& name = data.definition.fonts.at(p.font);
        if (auto* font = accessor.GetFont(name.c_str())) mpFont = font;
        else {
            u32 size=0; auto* resource = accessor.GetResource('font', name.c_str(), &size);
            if (!resource || !size) throw galaxy::assets::AssetError("missing bounded layout font");
            auto* owned_font = create<ut::ResFont>();
            if (!owned_font->SetResource(resource, size)) { Layout::DeleteObj(owned_font); throw galaxy::assets::AssetError("invalid layout font"); }
            mpFont = owned_font; mBits.bAllocFont = true;
        }
        mpMaterial = create<Material>(data.definition.materials.at(p.material), data, accessor);
    } catch (...) { SetFont(nullptr); FreeStringBuffer(); throw; }
}
Window::Window(const galaxy::assets::LayoutPane& p, const galaxy::compat::NativeLayoutData& data, ResourceAccessor& accessor)
    : Pane(p), mFrames(nullptr), mFrameNum(0) {
    mContentInflation = {p.inflation[0],p.inflation[1],p.inflation[2],p.inflation[3]};
    try {
        for (std::size_t i = 0; i < 4; ++i) mContent.vtxColors[i] = p.colors[i];
        coordinates(mContent.texCoordAry, p);
        mpMaterial = create<Material>(data.definition.materials.at(p.material), data, accessor);
        if (!p.frames.empty()) {
            mFrames = static_cast<Frame*>(Layout::AllocMemory(p.frames.size() * sizeof(Frame)));
            if (!mFrames) throw std::bad_alloc();
            mFrameNum = p.frames.size();
            for (unsigned i = 0; i < mFrameNum; ++i) new (mFrames + i) Frame;
            for (unsigned i = 0; i < mFrameNum; ++i) {
                mFrames[i].textureFlip = p.frames[i].texture_flip;
                mFrames[i].pMaterial = create<Material>(data.definition.materials.at(p.frames[i].material), data, accessor);
            }
        }
    } catch (...) {
        for (unsigned i = 0; i < mFrameNum; ++i) {
            if (mFrames[i].pMaterial) Layout::DeleteObj(mFrames[i].pMaterial);
            mFrames[i].~Frame();
        }
        if (mFrames) Layout::FreeMemory(mFrames);
        mFrames = nullptr; mFrameNum = 0;
        mContent.texCoordAry.Free();
        throw;
    }
}
Material::Material(const galaxy::assets::LayoutMaterial& m, const galaxy::compat::NativeLayoutData& data, ResourceAccessor&) : Material() {
    SetName(m.name.c_str());
    for (std::size_t i=0; i<3; ++i) mTevCols[i] = {m.tev_colors[i][0],m.tev_colors[i][1],m.tev_colors[i][2],m.tev_colors[i][3]};
    for (std::size_t i=0; i<4; ++i) mTevKCols[i] = bytes<GXColor>(m.konst_colors[i]);
    const auto tex = std::min<std::size_t>(m.textures.size(),GX_MAX_TEXMAP), srts = std::min<std::size_t>(m.srts.size(),10),
        gens = std::min<std::size_t>(m.texgens.size(),GX_MAX_TEXCOORD), tev = std::min<std::size_t>(m.tev_stages.size(),GX_MAX_TEVSTAGE),
        indirect = std::min<std::size_t>(m.indirect_stages.size(),GX_MAX_INDTEXSTAGE), ind_srt = std::min<std::size_t>(m.indirect_srts.size(),3);
    if (!(tex || srts || gens || tev || indirect || ind_srt || m.swaps || m.channel || m.material_color || m.alpha || m.blend)) return;
    ReserveGXMem(tex,srts,gens,tev,bool(m.swaps),indirect,ind_srt,bool(m.channel),bool(m.material_color),bool(m.alpha),bool(m.blend));
    if (!mpGXMem) throw std::bad_alloc();
    SetTextureNum(tex);
    for (std::size_t i=0; i<tex; ++i) {
        auto& output=GetTexMapAry()[i]; const auto& input=m.textures[i];
        output.ReplaceImage(data.textures.at(input.index).textures.at(0));
        output.SetWrapMode(GXTexWrapMode(input.wrap_s_filter & 3),GXTexWrapMode(input.wrap_t_filter & 3));
        output.SetFilter(GXTexFilter(((input.wrap_s_filter>>2)+GX_LINEAR)&7),GXTexFilter(((input.wrap_t_filter>>2)+GX_LINEAR)&1));
    }
    for (std::size_t i=0; i<srts; ++i) GetTexSRTAry()[i]=srt(m.srts[i]);
    SetTexCoordGenNum(gens); for (std::size_t i=0; i<gens; ++i) GetTexCoordGenAry()[i]=bytes<TexCoordGen>(m.texgens[i]);
    if (m.channel) GetChanCtrlAry()[0]=bytes<ChanCtrl>(*m.channel);
    if (m.material_color) GetMatColAry()[0]=bytes<GXColor>(*m.material_color);
    if (m.swaps) for (std::size_t i=0; i<4; ++i) GetTevSwapAry()[i]=bytes<TevSwapMode>(std::array<std::uint8_t,1>{(*m.swaps)[i]});
    for (std::size_t i=0; i<ind_srt; ++i) GetIndTexSRTAry()[i]=srt(m.indirect_srts[i]);
    SetIndStageNum(indirect); for (std::size_t i=0; i<indirect; ++i) GetIndirectStageAry()[i]=bytes<IndirectStage>(m.indirect_stages[i]);
    SetTevStageNum(tev); for (std::size_t i=0; i<tev; ++i) GetTevStageAry()[i]=bytes<TevStage>(m.tev_stages[i]);
    if (m.alpha) *GetAlphaComparePtr()=bytes<AlphaCompare>(*m.alpha);
    if (m.blend) *GetBlendModePtr()=bytes<BlendMode>(*m.blend);
}
void TexMap::ReplaceImage(const galaxy::assets::TplTexture& texture) {
    SetImage(const_cast<std::uint8_t*>(texture.image.data())); SetSize(texture.width,texture.height); SetTexelFormat(GXTexFmt(texture.format));
    SetPalette(const_cast<std::uint8_t*>(texture.palette.data())); SetPaletteFormat(GXTlutFmt(texture.palette_format));
    SetPaletteEntryNum(texture.palette_entries);
}
void TexMap::ReplaceImage(const void* source, std::size_t size, u32 id) {
    galaxy::assets::Tpl data(galaxy::assets::ByteView(source,size));
    if (id >= data.textures.size()) throw galaxy::assets::AssetError("TPL descriptor index outside resource");
    ReplaceImage(data.textures[id]);
}
bool Layout::Build(const void* source, std::size_t size, ResourceAccessor* accessor) {
    if (!accessor || mpRootPane || mpGroupContainer || mAnimTransList.GetSize() != 0) return false;
    try {
        auto data = galaxy::compat::decode_native_layout(source,size,*accessor);
        Layout candidate;
        candidate.mNativeSources=galaxy::compat::create_native_layout_sources(this);
        std::vector<Pane*> panes; panes.reserve(data->definition.panes.size());
        for (const auto& def : data->definition.panes) {
            Pane* pane = nullptr;
            switch (def.kind) {
            case 0x70616e31: pane=create<Pane>(def); break;
            case 0x70696331: pane=create<Picture>(def,*data,*accessor); break;
            case 0x74787431: pane=create<TextBox>(def,*data,*accessor); break;
            case 0x776e6431: pane=create<Window>(def,*data,*accessor); break;
            case 0x626e6431: pane=create<Bounding>(def); break;
            default: throw galaxy::assets::AssetError("unsupported native pane");
            }
            if (def.parent) panes[*def.parent]->AppendChild(pane); else candidate.mpRootPane=pane;
            panes.push_back(pane);
        }
        candidate.mpGroupContainer=create<GroupContainer>();
        for (const auto& def : data->definition.groups) {
            const res::Group empty{};
            auto* group = create<Group>(&empty, candidate.mpRootPane);
            candidate.mpGroupContainer->AppendGroup(group);
            std::memcpy(group->mName, def.name.data(), std::min(def.name.size(), sizeof(group->mName)-1));
            for (const auto& name : def.panes) {
                if (auto* target = candidate.mpRootPane->FindPaneByName(name.c_str(), true)) {
                    auto* link = create<detail::PaneLink>();
                    link->mTarget = target;
                    group->mPaneLinkList.PushBack(link);
                }
            }
        }
        mLayoutSize=Size(data->definition.size[0],data->definition.size[1]);
        _20=data->definition.centered ? ORIGINTYPE_CENTER : ORIGINTYPE_TOPLEFT;
        mNativeSources=std::move(candidate.mNativeSources);
        mTextureSources=std::move(data->sources);
        mpRootPane=candidate.mpRootPane; candidate.mpRootPane=nullptr;
        mpGroupContainer=candidate.mpGroupContainer; candidate.mpGroupContainer=nullptr;
        return true;
    } catch (const std::exception& error) { std::fprintf(stderr,"native layout rejected: %s\n",error.what()); return false; }
}
} // namespace nw4r::lyt
