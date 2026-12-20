#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include "assets/yaz0.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#include <cstring>

namespace {
using Buffer = std::vector<u8>;
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr,"BAA: %s\n",why); std::abort(); } }
void word(Buffer& b,u32 v) { b.push_back(v>>24);b.push_back(v>>16);b.push_back(v>>8);b.push_back(v); }
struct Reader : JAUAudioArcInterpreter {
    unsigned calls=0, waves=0, banks=0, categories=0;
    u32 first=0,second=0,length=0;
    const void* content=nullptr;
    void readWS(u32 a,const void* p,u32 c) override {++calls;++waves;first=a;second=c;content=p;}
    void readBNK(u32 a,const void* p) override {++calls;++banks;first=a;content=p;}
    void readBSC(const void* p,u32 n) override {++calls;content=p;length=n;}
    void readBST(const void* p,u32 n) override {++calls;content=p;length=n;}
    void readBSTN(const void* p,u32 n) override {++calls;content=p;length=n;}
    void readBMS(u32 a,const void* p,u32 n) override {++calls;first=a;content=p;length=n;}
    void readBMS_fromArchive(u32 a) override {++calls;first=a;}
    void newVoiceBank(u32 a,u32 b) override {++calls;first=a;second=b;}
    void newDynamicSeqBlock(u32 a) override {++calls;first=a;}
    void readBSFT(const void* p) override {++calls;content=p;}
    void readMaxSeCategory(int a,int b,int c) override {++calls;++categories;first=a;second=b;length=c;}
    void beginBNKList(u32 a,u32 b) override {++calls;first=a;second=b;}
    void endBNKList() override {++calls;}
};
Buffer command(u32 opcode,std::initializer_list<u32> args) {
    Buffer b;word(b,0x41415f3c);word(b,opcode);for(auto a:args)word(b,a);word(b,0x3e5f4141);return b;
}
void fixtures() {
    JKRFileLoader::initializeVolumeList();
    Reader r;
    for(auto opcode:{0x62736320u,0x62737420u,0x6273746eu}) {
        auto b=command(opcode,{64,68});b.resize(68,0x5a);
        require(r.parse(b.data(),b.size()) && r.length==4 && r.content==b.data()+64,"bounded sized payload command");
    }
    auto ws=command(0x77732020,{0x12345678,64,0x87654321});ws.resize(68,0);
    require(r.parse(ws.data(),ws.size())&&r.first==0x12345678&&r.second==0x87654321&&r.content==ws.data()+64,"big-endian wave arguments and full-width payload");
    auto seq=command(0x626d7320,{17,64,68});seq.resize(68);
    require(r.parse(seq.data(),seq.size())&&r.first==17&&r.length==4,"sequence span");
    auto bank=command(0x626e6b20,{9,64});bank.resize(68);
    require(r.parse(bank.data(),bank.size())&&r.first==9&&r.content==bank.data()+64,"bank payload");
    auto category=command(0x73656374,{0x00112233});
    require(r.parse(category.data(),category.size())&&r.first==0x11&&r.second==0x22&&r.length==0x33,"byte category arguments");
    auto voice=command(0x76626e6b,{4,5});require(r.parse(voice.data(),voice.size())&&r.first==4&&r.second==5,"voice bank");
    for(auto opcode:{0x64737162u,0x626d7361u}) {auto b=command(opcode,{23});require(r.parse(b.data(),b.size())&&r.first==23,"single argument command");}
    auto list=command(0x626c5f3c,{7,8});require(r.parse(list.data(),list.size())&&r.first==7&&r.second==8,"begin bank list");
    auto endlist=command(0x3e5f626c,{});require(r.parse(endlist.data(),endlist.size()),"end bank list");
    auto stream=command(0x62736674,{64});stream.resize(68);require(r.parse(stream.data(),stream.size())&&r.content==stream.data()+64,"stream file table");
    for(std::size_t n=0;n<category.size();++n)require(!r.parse(category.data(),n),"truncated command/terminator rejected");
    auto bad=command(0x62736320,{64,60});bad.resize(68);require(!r.parse(bad.data(),bad.size()),"reversed payload rejected");
    bad=command(0x626e6b20,{0,UINT32_MAX});require(!r.parse(bad.data(),bad.size()),"outside payload rejected");
    bad=command(0xdeadbeef,{});require(!r.parse(bad.data(),bad.size()),"unknown command rejected");
    require(!r.parse(reinterpret_cast<void*>(1)),"unsized unknown pointer is not read");
    alignas(64) static std::array<u8,1<<20> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");
    auto* heap=JKRExpHeap::createRoot(1,false);require(heap,"root");
    auto valid=command(0x64737162,{42});auto* owned=heap->alloc(valid.size(),32);std::memcpy(owned,valid.data(),valid.size());
    require(r.parse(owned)&&r.first==42,"actual unsized game API uses exact live allocation bounds");
    heap->free(owned);heap->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena shutdown");
}
void corpus(const char* name) {
    std::ifstream in(name,std::ios::binary|std::ios::ate);require(bool(in),"corpus open");
    auto n=in.tellg();require(n>0&&n<32*1024*1024,"corpus size");Buffer input(static_cast<std::size_t>(n));in.seekg(0);require(bool(in.read(reinterpret_cast<char*>(input.data()),input.size())),"corpus read");
    galaxy::assets::Bytes decoded=galaxy::assets::is_yaz0(galaxy::assets::ByteView(input.data(),input.size()))?galaxy::assets::decompress_yaz0(galaxy::assets::ByteView(input.data(),input.size()),32*1024*1024):galaxy::assets::Bytes(std::move(input));
    Reader r;require(r.parse(decoded.data(),decoded.size()),"original BAA command stream");
    require(r.calls>0,"original startup archive dispatches actual commands");
    std::printf("original BAA bytes=%zu commands=%u waves=%u banks=%u categories=%u; callback dispatch only, child payload decoding unverified\n",decoded.size(),r.calls,r.waves,r.banks,r.categories);
}
}
int main(int argc,char** argv) {
    fixtures(); if(argc==3&&!std::strcmp(argv[1],"--corpus"))corpus(argv[2]);else require(argc==1,"usage: audio_archive_test [--corpus SMR.szs]");
    std::puts("native bounded BAA interpreter passed; no DSP/audio playback");
}
