#include "graphics/native_gx_sdk.hpp"
#include "graphics/native_timg.hpp"
#include "starlet/gx/texture.hpp"
#include "compat/native_heap.hpp"
#include "compat/native_bti.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JUtility/JUTTexture.hpp>
#include <JSystem/J3DGraphBase/J3DTexture.hpp>
#undef gx
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include <stdexcept>
using namespace galaxy::gx;
using namespace starlet::gx;
namespace {
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"runtime texture: %s\n",why);std::abort();}}
struct Sink:CommandSink {
    bool draw(const State&,const Draw&,MemoryReader&)override{return true;}
    bool bp_write(const State&,std::uint8_t,std::uint32_t)override{return true;}
    bool invalidate_vertices()override{return true;}
};
}
namespace {
using Buffer = std::vector<u8>;
void put16(Buffer& bytes, unsigned at, u16 value) { bytes[at] = value >> 8; bytes[at+1] = value; }
void put32(Buffer& bytes, unsigned at, u32 value) { put16(bytes, at, value >> 16); put16(bytes, at+2, value); }
Buffer bti(bool indexed = false, bool mip = false) {
    Buffer bytes(indexed ? 96 : mip ? 192 : 64);
    bytes[0] = indexed ? 8 : 4; put16(bytes, 2, 4); put16(bytes, 4, 4);
    bytes[6] = 2; bytes[7] = 1; bytes[20] = mip ? 5 : 1; bytes[21] = 1;
    bytes[16] = mip; bytes[23] = mip ? 16 : 0; bytes[24] = mip ? 3 : 1;
    put16(bytes, 26, 0xff9c); put32(bytes, 28, 32);
    if (indexed) { bytes[8] = 1; bytes[9] = 1; put16(bytes, 10, 16); put32(bytes, 12, 64); }
    for (std::size_t i = 32; i < bytes.size(); ++i) bytes[i] = u8(i * 3);
    return bytes;
}
void sealed_bti_source(JKRExpHeap* root, NativeGx& context) {
    const auto before = root->getTotalFreeSize();
    const auto sources = context.source_count(), registered = context.source_bytes();
    auto* source = JKRExpHeap::create(32768, root, false);
    auto* consumer = JKRExpHeap::create(32768, root, false);
    require(source && consumer, "standalone texture source/consumer heaps");
    const auto bytes = bti(true);
    auto* original = static_cast<u8*>(source->alloc(bytes.size(), 32));
    require(original, "original BTI allocation");
    std::memcpy(original, bytes.data(), bytes.size());
    require(source->alloc(source->getMaxAllocatableSize(16), 16), "seal BTI source heap");
    const auto sealed_free = source->getTotalFreeSize();
    const auto consumer_free = consumer->getTotalFreeSize();
    for (unsigned pass = 0; pass < 3; ++pass) {
        {
            galaxy::compat::HeapAllocationScope allocation(consumer);
            const auto* header = galaxy::compat::load_native_bti(original);
            JUTTexture texture(header, u8(0));
            texture.load(GX_TEXMAP0);
            require(context.finish(), "late BTI binds from sealed source");
            require(header->mWidth == 4 && header->mHeight == 4 &&
                    consumer->getTotalFreeSize() < consumer_free,
                    "native BTI lifetime belongs to consumer");
        }
        consumer->freeAll();
        require(context.source_count() == sources && context.source_bytes() == registered &&
                consumer->getTotalFreeSize() == consumer_free && source->getTotalFreeSize() == sealed_free &&
                !std::memcmp(original, bytes.data(), bytes.size()),
                "BTI consumer clear releases copied resources without changing sealed source");
    }
    consumer->destroy(); source->destroy();
    require(root->getTotalFreeSize() == before, "sealed BTI test restores both heaps");
}
bool distant_timg_copy = false;
void expired_timg_reference() {
    Sink sink; NativeGx context(sink); NativeGxBinding binding(context);
    struct alignas(32) Image { ResTIMG header{}; std::array<u8, 32> pixels{}; } image;
    image.header.mImageDataOffset = sizeof(ResTIMG);
    auto lease = context.register_source(image.pixels.data(), image.pixels.size(), SourceEncoding::canonical_big_endian);
    require(bool(lease), "relocation source lease");
    ResTIMG relocated{};
    J3DTexture table(1, &relocated);
    table.setResTIMG(0, image.header);
    require(galaxy::compat::timg_image(&relocated) == image.pixels.data(), "live relocated source");
    const auto unchanged = relocated;
    lease.reset();
    require(!galaxy::compat::timg_image(&relocated) && context.error() == NativeError::missing_source,
            "retired relocation token rejects instead of exposing stale pixels");
    bool rejected = false;
    try { table.setResTIMG(0, relocated); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected && !std::memcmp(&unchanged, &relocated, sizeof(ResTIMG)),
            "invalid relocation leaves destination unchanged");
}
void check_bti(Buffer bytes, JKRExpHeap* root, NativeGx& context) {
    const auto original = bytes;
    const auto before = root->getTotalFreeSize();
    galaxy::assets::ByteView input(bytes.data(), bytes.size());
    const auto* header = galaxy::compat::load_native_bti(input, root);
    require(header->mWidth == input.be16(2) && header->mHeight == input.be16(4) &&
            header->mPaletteNum == input.be16(10) && header->mLodBias == s16(input.be16(26)) &&
            header->mImageDataOffset == input.be32(28), "native BTI header fields");
    const auto image_bytes = GXGetTexBufferSize(header->mWidth, header->mHeight, header->mFormat,
                                               header->mImageNum > 1, header->mImageNum);
    const auto* base = reinterpret_cast<const u8*>(header);
    require(!std::memcmp(base + header->mImageDataOffset, bytes.data() + input.be32(28), image_bytes), "canonical BTI image bytes");
    if (header->mPaletteNum) require(!std::memcmp(base + header->mPaletteDataOffset, bytes.data() + input.be32(12), header->mPaletteNum * 2), "canonical BTI palette bytes");
    require(bytes == original, "BTI input immutable");
    bytes.clear(); bytes.shrink_to_fit();
    {
        galaxy::compat::HeapAllocationScope game(root);
        ResTIMG relocated[2]{};
        J3DTexture table(2, relocated);
        table.setResTIMG(0, *header);
        table.setResTIMG(1, relocated[0]);
        table.setResTIMG(0, relocated[0]);
        const ResTIMG moved = relocated[1];
        const auto a = reinterpret_cast<std::uintptr_t>(base), b = reinterpret_cast<std::uintptr_t>(&moved);
        distant_timg_copy |= (a > b ? a - b : b - a) > UINT32_MAX;
        require(galaxy::compat::timg_image(&moved) == base + header->mImageDataOffset &&
                (!header->mPaletteNum || galaxy::compat::timg_palette(&moved) == base + header->mPaletteDataOffset),
                "copied and moved TIMG headers retain exact full-width image/palette references");
        JUTTexture texture(&moved, 0); texture.load(GX_TEXMAP0);
        require(texture.mImage == base + header->mImageDataOffset, "actual SDK resolves relocated image");
        if (!context.finish()) { std::fprintf(stderr, "BTI bind failure format=%u error=%u decoder=%u\n", unsigned(header->mFormat), unsigned(context.error()), unsigned(context.decoder_status().error)); std::abort(); }
        galaxy::compat::HostAllocationScope host;
        const auto capture = capture_texture(context.state(), 0, context, TextureCmprModel::s3tc_candidate_v1);
        if (!capture) { std::fprintf(stderr, "BTI capture: %s\n", capture.message.c_str()); std::abort(); }
    }
    require(context.source_count() == (header->mPaletteNum ? 2u : 1u), "exact BTI source leases");
    root->freeAll();
    require(context.source_count() == 0 && root->getTotalFreeSize() == before, "BTI scene disposal releases payload and leases");
}
void reject_bti(Buffer bytes, JKRExpHeap* root, NativeGx& context) {
    const auto before = root->getTotalFreeSize(); bool rejected = false;
    try { galaxy::compat::load_native_bti(galaxy::assets::ByteView(bytes.data(), bytes.size()), root); }
    catch (const galaxy::assets::AssetError&) { rejected = true; }
    require(rejected && context.source_count() == 0 && root->getTotalFreeSize() == before, "malformed BTI rollback");
}
void original_bti(const char* directory, JKRExpHeap* root, NativeGx& context) {
    unsigned archives = 0, textures = 0;
    for (const auto& path : std::filesystem::recursive_directory_iterator(directory)) {
        if (path.path().extension() != ".arc") continue;
        std::ifstream file(path.path(), std::ios::binary);
        Buffer raw{std::istreambuf_iterator<char>(file), {}};
        galaxy::assets::Bytes data(std::move(raw));
        if (is_yaz0(data)) data = decompress_yaz0(data, 32*1024*1024);
        galaxy::assets::RarcArchive archive(std::move(data)); ++archives;
        for (std::size_t i = 0; i < archive.entries().size(); ++i) {
            if (archive.entries()[i].is_directory() || std::filesystem::path(archive.entry_name(i)).extension() != ".bti") continue;
            const auto data = archive.file(i);
            std::printf("BTI %s/%s\n", path.path().filename().c_str(), std::string(archive.entry_name(i)).c_str());
            check_bti(Buffer(data.data(), data.data()+data.size()), root, context); ++textures;
        }
    }
    require(archives && textures, "original BTI corpus nonempty");
    std::printf("original BTI corpus archives=%u textures=%u passed\n", archives, textures);
}
}
int main(int argc, char** argv){
    JKRFileLoader::initializeVolumeList();
    alignas(64) static std::array<u8,8*1024*1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");
    auto* root=JKRExpHeap::createRoot(1,false);require(root,"root");
    expired_timg_reference();
    Sink sink;NativeGx context(sink);NativeGxBinding binding(context);
    const auto before=root->getTotalFreeSize();std::uint32_t previous=0;
    std::shared_ptr<const TextureSnapshot> snapshot;
    for(unsigned pass=0;pass<3;++pass){
        {
            galaxy::compat::HeapAllocationScope game(root);
            JUTTexture texture(16,8,GX_TF_RGB565);
            require(texture.getWidth()==16&&texture.getHeight()==8&&texture.getCaptureFlag(),"actual JUTTexture metadata");
            require(context.source_count()==1&&context.source_bytes()==256,"exact image lease");
            texture.mImage[0]=0xf8;texture.mImage[1]=0;
            texture.load(GX_TEXMAP0);require(context.finish(),"actual SDK texture bind");
            const auto token=context.state().bp(0x94)<<5;
            require(token&&token!=previous,"allocation reuse receives a fresh token");previous=token;
            {galaxy::compat::HostAllocationScope host;
             auto capture=capture_texture(context.state(),0,context);require(bool(capture),"owned image capture");snapshot=capture.snapshot;}
            require(snapshot->levels()[0].rgba[0]==255&&snapshot->levels()[0].rgba[1]==0,"canonical RGB565 bytes");
        }
        require(context.source_count()==0&&context.source_bytes()==0&&root->getTotalFreeSize()==before,"destruction unregisters image and releases all game allocations");
        std::array<u8,1> byte{};require(!context.copy(previous,byte.data(),1),"retired texture token is unreadable");
        require(snapshot->levels()[0].rgba[0]==255,"captured image outlives original allocation");
    }
    {
        galaxy::compat::HeapAllocationScope game(root);
        (void)new JUTTexture(16,8,GX_TF_RGB565);
        require(context.source_count()==1,"live arena-owned texture");
    }
    root->freeAll();require(context.source_count()==0&&root->getTotalFreeSize()==before,"heap disposal unregisters images before their storage expires");
    bool rejected=false;try{JUTTexture invalid(0,8,GX_TF_RGB565);}catch(const std::invalid_argument&){rejected=true;}require(rejected,"invalid dimensions reject before allocation");
    sealed_bti_source(root, context);
    check_bti(bti(), root, context); check_bti(bti(true), root, context); check_bti(bti(false, true), root, context);
    for (unsigned failure = 0; failure < 10; ++failure) {
        auto bytes = bti(true);
        switch (failure) {
        case 0: bytes.resize(31); break;
        case 1: put16(bytes, 2, 2048); break;
        case 2: bytes[0] = 7; break;
        case 3: bytes[16] = 2; break;
        case 4: bytes[24] = 0; break;
        case 5: bytes[23] = 8; break;
        case 6: put32(bytes, 28, 33); break;
        case 7: bytes.resize(63); break;
        case 8: put32(bytes, 12, 32); break;
        case 9: put16(bytes, 10, 17); break;
        }
        reject_bti(std::move(bytes), root, context);
    }
    bool unbounded = false;
    const auto unknown = bti();
    try { galaxy::compat::load_native_bti(unknown.data()); } catch (const galaxy::assets::AssetError&) { unbounded = true; }
    require(unbounded, "unbounded BTI rejects");
    if (argc == 2) original_bti(argv[1], root, context); else require(argc == 1, "usage: runtime_texture_test [ObjectData]");
    root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena shutdown");
    require(snapshot->levels()[0].rgba[0]==255,"platform snapshot remains valid after entire game arena lifetime");
    std::printf("TIMG copy across more than 4 GiB: %u; expired tokens rejected\n", unsigned(distant_timg_copy));
    std::puts("actual runtime textures: exact leases, canonical pixels, reuse, snapshots and heap disposal passed");
}
