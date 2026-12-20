#include <JSystem/JAudio2/JAUSoundTable.hpp>
#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include "assets/yaz0.hpp"
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>

namespace {
using Buffer=std::vector<u8>;
using galaxy::assets::ByteView;
void require(bool value,const char* why){if(!value){std::fprintf(stderr,"sound table: %s\n",why);std::abort();}}
void put(Buffer& bytes,unsigned at,u32 word){for(unsigned i=0;i<4;++i)bytes.at(at+i)=word>>(24-i*8);}
JAISoundID id(unsigned section,unsigned group,unsigned item){return JAISoundID(section,group,item);}
Buffer fixture(){
    Buffer bytes(160);put(bytes,0,0x42535420);put(bytes,12,16);put(bytes,16,3);put(bytes,20,32);put(bytes,28,32);
    put(bytes,32,2);put(bytes,36,48);put(bytes,48,6);put(bytes,52,0x12345678);
    put(bytes,56,0x51000060);put(bytes,60,0x62000068);put(bytes,64,0x73000070);
    put(bytes,68,0x50000000);put(bytes,72,0x50000060);put(bytes,76,0x40000078);
    put(bytes,96,0x07801234);put(bytes,100,0x9abc0000);
    put(bytes,104,0x0bff1357);put(bytes,108,0x2468a0b0);
    put(bytes,112,0x01c055aa);put(bytes,116,128);put(bytes,120,0x63110203);
    std::strcpy(reinterpret_cast<char*>(bytes.data()+128),"AudioRes/Stream/Title.ast");return bytes;
}
void fixtures(JKRHeap* heap){
    galaxy::compat::HeapAllocationScope allocation(heap);
    JAUSoundTable table(false);require(!table.isValid()&&table.getTypeID(id(0,0,0))==255&&!table.getData(id(0,0,0)),"uninitialized table queries are empty");
    auto bytes=fixture(),original=bytes;table.init(bytes.data(),bytes.size());
    require(table.isValid()&&table.getNumGroups_inSection(0)==2&&table.getNumGroups_inSection(1)==-1&&table.getNumItems_inGroup(2,0)==6,"sparse/shared sections and groups");
    const auto* se=static_cast<const JAUSoundTableSe*>(table.getData(id(0,0,0)));
    const auto* bgm=static_cast<const JAUSoundTableBgm*>(table.getData(id(0,0,1)));
    const auto* stream=static_cast<const JAUSoundTableStream*>(table.getData(id(0,0,2)));
    require(se&&se->mPriority==7&&se->mVolume==128&&se->mAudibleSw==0x1234&&se->mSoundSw==0x9abc,"SE typed fields decoded");
    require(bgm&&bgm->mPriority==11&&bgm->mVolume==255&&bgm->mResourceId==0x1357&&bgm->mChordResId==0x2468&&bgm->mSoundSw==0xa0b0,"BGM typed fields decoded");
    require(stream&&stream->mChannelCtrl==0x55aa&&stream->mStreamFileNameOffset==128&&
        !std::strcmp(table.getStreamFilePath(id(0,0,2)),"AudioRes/Stream/Title.ast"),"stream fields and owned path");
    require(table.getData(id(2,0,4))==se&&table.getTypeID(id(0,0,0))==0x51&&table.getTypeID(id(2,0,4))==0x50,"shared payload preserves distinct per-slot type bits");
    require(table.getTypeID(id(0,0,3))==0x50&&!table.getData(id(0,0,3))&&!table.getHeader(id(0,0,3)),"null payload retains type");
    const auto* header=table.getHeader(id(0,0,5));require(header&&header->mPriority==99&&header->mVolume==17&&header->mResourceId==0x0203,"common header has a real native object");
    require(!table.getData(id(0,1,0))&&!table.getData(id(0,0,6))&&!table.getStreamFilePath(id(0,0,0))&&table.getTypeID(JAISoundID(UINT32_MAX))==255,"missing and anonymous query behavior");
    require(bytes==original&&table.getResource()!=bytes.data()&&!std::memcmp(table.getResource(),bytes.data(),bytes.size()),"immutable canonical resource retained");
    for(unsigned at:{0u,12u,16u,20u,32u,36u,48u,56u,60u,64u,116u}){
        auto bad=bytes;put(bad,at,UINT32_MAX);bool rejected=false;
        try{table.init(bad.data(),bad.size());}catch(const galaxy::assets::AssetError&){rejected=true;}
        require(rejected&&table.getData(id(0,0,0))==se,"bad reload is transactional");
    }
    auto conflict=bytes;put(conflict,72,0x60000060);bool rejected=false;
    try{table.init(conflict.data(),conflict.size());}catch(const galaxy::assets::AssetError&){rejected=true;}
    require(rejected,"same payload cannot acquire a conflicting type");
    const auto required=128+std::strlen("AudioRes/Stream/Title.ast")+1;
    for(unsigned size=1;size<required;++size){rejected=false;try{table.init(bytes.data(),size);}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"truncated BST rejected");}
    auto unterminated=bytes;std::fill(unterminated.begin()+128,unterminated.end(),'x');rejected=false;
    try{table.init(unterminated.data(),unterminated.size());}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"unterminated stream path rejected");
    rejected=false;try{table.init(reinterpret_cast<void*>(1));}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"unsized unknown pointer rejected before read");
    rejected=false;try{table.init(nullptr,1);}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected&&table.isValid(),"invalid null extent preserves metadata");
    bytes.clear();require(se->mSoundSw==0x9abc&&!std::strcmp(table.getStreamFilePath(id(0,0,2)),"AudioRes/Stream/Title.ast"),"metadata outlives source bytes");
    {galaxy::compat::AudioResourceScope source({original.data(),original.size()});table.init(original.data());}
    require(table.getTypeID(id(0,0,2))==0x73,"bounded unsized dispatch");
    auto* solid=JKRSolidHeap::create(0x1000,heap,false);require(solid,"copy source solid heap");
    auto* copy=solid->alloc(original.size(),4);std::memcpy(copy,original.data(),original.size());table.init(copy,original.size());solid->destroy();
    require(table.getHeader(id(0,0,1))->mResourceId==0x1357,"sized copied resource does not borrow its solid source");
    table.init(nullptr);require(!table.isValid()&&!table.getResource()&&!table.getData(id(0,0,0)),"reset releases the table");
}
void compare(const JAUSoundTable& table,ByteView bytes){
    galaxy::compat::HostAllocationScope reference;
    unsigned groups=0,items=0,streams=0;const auto root=bytes.be32(12),sections=bytes.be32(root);
    for(unsigned s=0;s<sections;++s){const auto section=bytes.be32(root+4+s*4);
        if(!section){require(table.getNumGroups_inSection(s)==-1,"original null section");continue;}
        const auto count=bytes.be32(section);require(table.getNumGroups_inSection(s)==s32(count),"original group count");
        for(unsigned g=0;g<count;++g){const auto group=bytes.be32(section+4+g*4);
            if(!group){require(table.getNumItems_inGroup(s,g)==-1,"original null group");continue;}
            ++groups;const auto count=bytes.be32(group);require(table.getNumItems_inGroup(s,g)==s32(count),"original item count");
            for(unsigned i=0;i<count;++i){++items;const auto identity=id(s,g,i);const auto word=bytes.be32(group+8+i*4),at=word&0xffffff;
                require(table.getTypeID(identity)==u8(word>>24),"every original type ID");
                const auto* header=table.getHeader(identity);const auto* data=table.getData(identity);
                if(!at){require(!data&&!header,"original null payload");continue;}
                require(data&&header&&header->mPriority==bytes.u8(at)&&header->mVolume==bytes.u8(at+1)&&header->mResourceId==bytes.be16(at+2),"every original native header");
                switch((word>>24)&0xf0){
                case 0x50:{const auto* v=static_cast<const JAUSoundTableSe*>(data);require(v->mAudibleSw==bytes.be16(at+2)&&v->mSoundSw==bytes.be16(at+4),"all original SE metadata");break;}
                case 0x60:{const auto* v=static_cast<const JAUSoundTableBgm*>(data);require(v->mResourceId==bytes.be16(at+2)&&v->mChordResId==bytes.be16(at+4)&&v->mSoundSw==bytes.be16(at+6),"all original BGM metadata");break;}
                case 0x70:{++streams;const auto* v=static_cast<const JAUSoundTableStream*>(data);const auto path=bytes.be32(at+4);require(v->mChannelCtrl==bytes.be16(at+2)&&std::string(table.getStreamFilePath(identity))==bytes.cstring(path,bytes.size()-path),"all original stream metadata and filenames");break;}
                case 0x40:break;
                default:require(false,"unexpected original type");
                }
            }
        }
    }
    require(!std::memcmp(table.getResource(),bytes.data(),bytes.size()),"original resource unchanged");
    std::printf("original BST sections=%u groups=%u items=%u streams=%u bytes=%zu\n",sections,groups,items,streams,bytes.size());
}
struct Reader:JAUAudioArcInterpreter{
    JAUSoundTable& table;unsigned calls=0;explicit Reader(JAUSoundTable& value):table(value){}
    void readBST(const void* data,u32 size)override{++calls;table.init(data,size);compare(table,{data,size});}
    void readWS(u32,const void*,u32)override{} void readBNK(u32,const void*)override{}
    void readBSC(const void*,u32)override{} void readBSTN(const void*,u32)override{}
    void readBMS(u32,const void*,u32)override{} void readBMS_fromArchive(u32)override{}
    void newVoiceBank(u32,u32)override{} void newDynamicSeqBlock(u32)override{}
    void readBSFT(const void*)override{} void readMaxSeCategory(int,int,int)override{}
    void beginBNKList(u32,u32)override{} void endBNKList()override{}
};
void corpus(ByteView bytes,JKRHeap* heap){
    galaxy::compat::HeapAllocationScope allocation(heap);JAUSoundTable table(false);Reader reader(table);
    require(reader.parse(bytes.data(),bytes.size())&&reader.calls==1,"real BAA dispatches BST once");
}
}
int main(int argc,char** argv){
    alignas(64)static std::array<u8,16<<20> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");auto* root=JKRExpHeap::createRoot(1,false);require(root,"root");JKRFileLoader::initializeVolumeList();
    fixtures(root);const auto before=root->getTotalFreeSize();
    if(argc==2){std::ifstream file(argv[1],std::ios::binary|std::ios::ate);require(bool(file),"original SMR open");auto size=file.tellg();require(size>0&&size<32*1024*1024,"SMR extent");Buffer data(static_cast<std::size_t>(size));file.seekg(0);require(bool(file.read(reinterpret_cast<char*>(data.data()),data.size())),"SMR read");
        auto decoded=galaxy::assets::is_yaz0({data.data(),data.size()})?galaxy::assets::decompress_yaz0({data.data(),data.size()},32*1024*1024):galaxy::assets::Bytes(std::move(data));
        corpus(ByteView(decoded),root);require(root->getTotalFreeSize()==before,"expandable metadata released");
        auto* solid=JKRSolidHeap::create(3<<20,root,false);require(solid,"solid corpus heap");corpus(ByteView(decoded),solid);solid->destroy();require(root->getTotalFreeSize()==before,"solid metadata released");
    }else require(argc==1,"usage: sound_table_test [SMR.szs]");
    require(root->check(),"heap invariants");root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena cleanup");std::puts("bounded native sound metadata passed");
}
