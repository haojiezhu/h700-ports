#include "compat/native_sound_animation.hpp"
#include "compat/native_heap.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include <JSystem/JAudio2/JAUSoundAnimator.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {
using galaxy::assets::ByteView;
using Buffer = std::vector<u8>;
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
void put32(Buffer& b, unsigned at, u32 value) { for (unsigned i=0;i<4;++i) b.at(at+i)=value>>(24-i*8); }
void compare(const JAUSoundAnimation& animation, ByteView bytes) {
    require(animation.mControl && animation.getNumSounds()==bytes.be16(0), "native control and count");
    for (unsigned i=0;i<animation.getNumSounds();++i) {
        const auto p=bytes.subview(8+std::size_t(i)*32,32);
        const auto* n=animation.getSound(i);
        require(u32(n->getSoundID())==p.be32(0) && n->mFlags==p.be32(16) && n->_1C==p.be32(28), "event IDs, flags and tail");
        for (auto value : {std::pair<const float*,unsigned>{&n->mNoteOnTime,4},{&n->mNoteOffTime,8},{&n->mBasePitch,12}}) {
            u32 bits; std::memcpy(&bits,value.first,4); require(bits==p.be32(value.second), "float bits preserved");
        }
        require(n->mBaseVolume==p.u8(20) && u8(n->mPitchDelta)==p.u8(21) && n->mPlayTime==p.u8(22) &&
                n->mBasePan==p.u8(23) && u8(n->mVolumeDelta)==p.u8(24) && n->mRepeatInterval==p.u8(25) &&
                u8(n->_1A)==p.u8(26), "byte parameters and signed deltas");
    }
    for (int index : {-1,int(animation.getNumSounds())}) {
        bool rejected=false;
        try { (void)animation.getSound(index); } catch (const galaxy::assets::AssetError&) { rejected=true; }
        require(rejected,"event bounds reject");
    }
}
Buffer fixture() {
    Buffer b(8+3*32); b[1]=3;
    for (unsigned i=0;i<3;++i) {
        const auto at=8+i*32;
        put32(b,at,0x000b0080+i); put32(b,at+4,0x3f800000+i*0x800000);
        put32(b,at+8,0x40800000); put32(b,at+12,0x3f800000);
        put32(b,at+16,i==1?0x80:0x04); b[at+20]=127; b[at+21]=0xfe;
        b[at+22]=2; b[at+23]=64; b[at+24]=0xf9; b[at+25]=3; b[at+26]=0x80;
        put32(b,at+28,0x12345678+i);
    }
    put32(b,8+4,0x80000000);
    return b;
}
void fixtures(JKRExpHeap* heap) {
    const auto before=heap->getTotalFreeSize();
    const auto original=fixture(); const JAUSoundAnimation* animation;
    {
        auto input=original;
        animation=galaxy::compat::load_native_sound_animation(ByteView(input.data(),input.size()),heap);
        compare(*animation,ByteView(original.data(),original.size()));
        require(input==original,"input remains canonical");
        std::fill(input.begin(),input.end(),0xcc);
    }
    compare(*animation,ByteView(original.data(),original.size()));
    const auto valid_free=heap->getTotalFreeSize();
    for (unsigned size=0;size<original.size();++size) {
        bool rejected=false;
        try { galaxy::compat::load_native_sound_animation(ByteView(original.data(),size),heap); }
        catch (const galaxy::assets::AssetError&) { rejected=true; }
        require(rejected && heap->getTotalFreeSize()==valid_free,"truncated event table rejects without leaked anchor");
    }
    for (unsigned field : {4u,12u,16u,20u}) {
        auto bad=original; put32(bad,field,0x7fc00001); bool rejected=false;
        try { galaxy::compat::load_native_sound_animation(ByteView(bad.data(),bad.size()),heap); }
        catch (const galaxy::assets::AssetError&) { rejected=true; }
        require(rejected && heap->getTotalFreeSize()==valid_free,"invalid header or nonfinite events reject transaction");
    }
    auto bad=original;bad[8+32+25]=0;bool rejected=false;
    try { galaxy::compat::load_native_sound_animation(ByteView(bad.data(),bad.size()),heap); }
    catch (const galaxy::assets::AssetError&) { rejected=true; }
    require(rejected,"zero interval cannot reach modulo arithmetic");
    std::array<u8,8> empty{};
    const auto* zero=galaxy::compat::load_native_sound_animation(ByteView(empty.data(),empty.size()),heap);
    compare(*zero,ByteView(empty.data(),empty.size()));
    heap->freeAll(); require(heap->getTotalFreeSize()==before,"heap disposal releases event storage and anchors");
}
void corpus(const char* directory,JKRExpHeap* heap) {
    unsigned archives=0,animations=0,events=0;
    for (const auto& path:std::filesystem::recursive_directory_iterator(directory)) {
        if(path.path().extension()!=".arc")continue;
        std::ifstream file(path.path(),std::ios::binary);
        galaxy::assets::Bytes bytes(Buffer{std::istreambuf_iterator<char>(file),{}});
        if(galaxy::assets::is_yaz0(bytes))bytes=galaxy::assets::decompress_yaz0(bytes,32*1024*1024);
        galaxy::assets::RarcArchive archive(std::move(bytes));++archives;
        for(std::size_t i=0;i<archive.entries().size();++i) {
            if(archive.entries()[i].is_directory() || std::filesystem::path(archive.entry_name(i)).extension()!=".bas")continue;
            auto source=archive.file(i);
            if(galaxy::assets::is_yaz0(source))source=galaxy::assets::decompress_yaz0(source,32*1024*1024);
            const auto before=heap->getTotalFreeSize();
            for(unsigned repeat=0;repeat<3;++repeat) {
                const auto* animation=galaxy::compat::load_native_sound_animation(ByteView(source),heap);
                compare(*animation,ByteView(source));
                heap->freeAll();require(heap->getTotalFreeSize()==before,"repeated original-resource disposal");
            }
            events+=source.be16(0);++animations;
        }
    }
    std::printf("original BAS archives=%u animations=%u events=%u three disposal cycles PASS\n",archives,animations,events);
    require(animations>0,"BAS corpus must not be empty");
}
}
int main(int argc,char** argv) {
    try {
        alignas(64)static std::array<u8,2<<20> arena;
        require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"configure arena");
        auto* root=JKRExpHeap::createRoot(1,false);require(root,"root heap");
        fixtures(root);
        if(argc==2)corpus(argv[1],root);else require(argc==1,"usage: sound_animation_test [ObjectData]");
        root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena shutdown");
        std::puts("native sound animation contracts passed");
    } catch(const std::exception& e) { std::fprintf(stderr,"sound animation: %s\n",e.what());return 1; }
}
