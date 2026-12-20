#include <JSystem/JAudio2/JAUSoundTable.hpp>
#include <JSystem/JAudio2/JAUAudioArcInterpreter.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include <Game/AudioLib/AudSoundNameConverter.hpp>
#include "compat/native_audio_resource.hpp"
#include "compat/native_heap.hpp"
#include "assets/yaz0.hpp"
#include "assets/byte_view.hpp"
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {
using Buffer=std::vector<u8>;
using galaxy::assets::ByteView;
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"sound names: %s\n",why);std::abort();}}
void put(Buffer& bytes,unsigned at,u32 value){for(unsigned i=0;i<4;++i)bytes.at(at+i)=value>>(24-8*i);}
JAISoundID id(unsigned section,unsigned group,unsigned item){return JAISoundID(section,group,item);}
Buffer fixture(){
    Buffer bytes(96);put(bytes,0,0x4253544e);put(bytes,12,16);put(bytes,16,3);put(bytes,20,32);put(bytes,28,32);
    put(bytes,32,2);put(bytes,40,48);put(bytes,48,3);put(bytes,52,72);put(bytes,56,80);put(bytes,64,88);
    std::memcpy(bytes.data()+72,"SY",3);std::memcpy(bytes.data()+80,"alpha",6);std::memcpy(bytes.data()+88,"beta",5);return bytes;
}
void fixtures(JKRHeap* heap){
    JAISoundID identity(0x1234abcd);require(identity.getSectionID()==0x12&&identity.getGroupID()==0x34&&identity.getWaveID()==0xabcd,"canonical sound identity getters");
    require(u32(id(0x12,0x34,0xabcd))==0x1234abcd,"canonical sound identity construction");
    identity.setSectionID(0xa1);identity.setGroupID(0xb2);identity.setWaveID(0xc3d4);require(u32(identity)==0xa1b2c3d4,"partial setters preserve canonical fields");
    JAISoundID unset;unset.set(0x12,0x34,0xabcd);require(u32(unset)==0x1234abcd,"complete set initializes all identity bits");
    JAUSoundNameTable names(false);require(names.getNumGroups_inSection(0)==-1&&!names.getItem(nullptr,0),"empty table queries are bounded");
    auto bytes=fixture();const auto original=bytes;
    names.init(bytes.data(),bytes.size());
    require(names.getNumGroups_inSection(0)==2&&names.getNumGroups_inSection(1)==-1&&names.getNumGroups_inSection(2)==2,"sparse and shared section offsets");
    require(names.getNumItems_inGroup(0,0)==3&&names.getNumItems_inGroup(0,1)==-1,"sparse groups");
    require(!std::strcmp(names.getName(id(0,0,0)),"alpha")&&!names.getName(id(0,0,1))&&!std::strcmp(names.getName(id(2,0,2)),"beta"),"owned names and nullable leaf offsets");
    require(!names.getName(id(0,0,3))&&!std::strcmp(names.getName(id(1,0,0)),"")&&!std::strcmp(names.getName(JAISoundID(UINT32_MAX)),"<Anonymous>"),"invalid and anonymous query behavior");
    require(!std::strcmp(names.getGroupName(id(2,0,0)),"SY")&&bytes==original,"category and immutable source");
    const auto* previous=names.getName(id(0,0,0));
    for(const auto at:{0u,12u,16u,20u,32u,40u,48u,52u,56u}){
        auto invalid=bytes;put(invalid,at,UINT32_MAX);bool rejected=false;
        try{names.init(invalid.data(),invalid.size());}catch(const galaxy::assets::AssetError&){rejected=true;}
        require(rejected&&names.getName(id(0,0,0))==previous,"malformed offsets/counts preserve prior metadata");
    }
    for(unsigned size=1;size<93;++size){bool rejected=false;try{names.init(bytes.data(),size);}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"truncated name table rejected");}
    auto unterminated=bytes;std::fill(unterminated.begin()+80,unterminated.end(),'a');bool rejected=false;
    try{names.init(unterminated.data(),unterminated.size());}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"unterminated name rejected");
    rejected=false;try{names.init(reinterpret_cast<void*>(1));}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"unknown unsized pointer rejected without read");
    auto* solid=JKRSolidHeap::create(0x4000,heap,false);require(solid,"sized-copy fixture heap");
    void* copy=solid->alloc(bytes.size(),8);require(copy,"actual solid allocation");std::memcpy(copy,bytes.data(),bytes.size());
    {galaxy::compat::HeapAllocationScope allocations(heap);names.init(copy,bytes.size());require(JKRHeap::findFromRoot(names.mNative.get())==heap,"decoded metadata uses actual game heap");}
    solid->destroy();bytes.clear();require(!std::strcmp(names.getName(id(2,0,2)),"beta"),"names outlive solid source");
    {galaxy::compat::AudioResourceScope scope({original.data(),original.size()});names.init(original.data());}
    require(!std::strcmp(names.getName(id(0,0,0)),"alpha"),"bounded unsized BAA dispatch");
    names.init(nullptr);require(names.getNumGroups_inSection(0)==-1,"explicit reset releases metadata");
}
void index_collisions(JKRHeap* heap){
    Buffer bytes(128);put(bytes,0,0x4253544e);put(bytes,12,16);put(bytes,16,3);put(bytes,20,32);put(bytes,24,48);put(bytes,28,64);
    put(bytes,32,1);put(bytes,40,80);put(bytes,80,3);put(bytes,84,108);put(bytes,88,112);put(bytes,92,116);put(bytes,96,112);
    std::memcpy(bytes.data()+108,"SY",3);std::memcpy(bytes.data()+112,"Aa",3);std::memcpy(bytes.data()+116,"BB",3);
    galaxy::compat::HeapAllocationScope allocations(heap);JAUSoundNameTable names(true);names.init(bytes.data(),bytes.size());AudSoundNameConverter actual;
    require(actual.mSoundNameData[0].mHash==actual.mSoundNameData[1].mHash,"fixture contains a real primary-hash collision");
    require(u32(actual.getSoundID("Aa"))==0&&u32(actual.getSoundID("BB"))==1,"hash collisions resolve by complete name, duplicates select first serialized identity");
    require(actual.getSoundID("Aa",actual.mSoundNameData[0].mHash+1).isAnonymous(),"incorrect precomputed hash does not match");
    actual.initNativeIndex();require(u32(actual.getSoundID("BB"))==1,"index rebuild is deterministic");
    delete[] actual.mGroupItemOffsets;delete[] actual.mSoundNameData;
}
struct Counts{unsigned sections=0,groups=0,items=0,nonnull=0;};
Counts compare(const JAUSoundNameTable& names,ByteView bytes){
    galaxy::compat::HostAllocationScope reference;
    Counts count;const auto root=bytes.be32(12);count.sections=bytes.be32(root);
    for(unsigned s=0;s<count.sections;++s){
        const auto section=bytes.be32(root+4+s*4);if(!section){require(names.getNumGroups_inSection(s)==-1,"missing original section");continue;}
        const auto groups=bytes.be32(section);require(names.getNumGroups_inSection(s)==s32(groups),"all original group counts");
        for(unsigned g=0;g<groups;++g){
            const auto group=bytes.be32(section+8+g*4);if(!group){require(names.getNumItems_inGroup(s,g)==-1,"missing original group");continue;}
            ++count.groups;const auto items=bytes.be32(group);require(names.getNumItems_inGroup(s,g)==s32(items),"all original item counts");
            const auto category=bytes.be32(group+4);require(std::string(names.getGroupName(id(s,g,0)))==(category?std::string(bytes.cstring(category,bytes.size()-category)):std::string{}),"all original category names");
            for(unsigned i=0;i<items;++i){++count.items;const auto at=bytes.be32(group+8+i*4);const auto* actual=names.getName(id(s,g,i));
                if(!at)require(!actual,"nullable original name");else{require(actual&&std::string(actual)==bytes.cstring(at,bytes.size()-at),"every original name byte");++count.nonnull;}
            }
        }
    }
    return count;
}
int converter(const JAUSoundNameTable& names,Counts count,JKRHeap* heap){
    AudSoundNameConverter actual;const auto free=heap->getFreeSize();galaxy::compat::HostAllocationScope reference;require(actual.mNumItems==s32(count.items)&&actual.mNumNameDatas==actual.mNumItems,"actual converter publishes all original names");
    unsigned checked=0;std::map<std::string,std::vector<u32>> expected;
    for(unsigned s=0;s<3;++s)for(int g=0;g<names.getNumGroups_inSection(s);++g)for(int i=0;i<names.getNumItems_inGroup(s,g);++i){
        const auto identity=id(s,g,i);const auto* name=names.getName(identity);require(name,"original converter requires nonnull names");expected[name].push_back(identity);
    }
    for(const auto& entry:expected){
        const auto& name=entry.first;
        const u32 result=actual.getSoundID(name.c_str());if(std::find(entry.second.begin(),entry.second.end(),result)==entry.second.end())std::fprintf(stderr,"converter lookup name=%s result=%08x expected_first=%08x count=%zu\n",name.c_str(),result,entry.second.front(),entry.second.size());require(std::find(entry.second.begin(),entry.second.end(),result)!=entry.second.end(),"actual converter returns an original identity for every name");++checked;
    }
    require(u32(actual.getSoundID("SE_SM_SIGNBOARD_HEY"))==0x000a00eb,"actual original game enumeration identity is preserved");
    require(actual.getSoundID(nullptr).isAnonymous()&&actual.getSoundID("unknown_native_fixture").isAnonymous(),"unknown and null names are anonymous");
    delete[] actual.mGroupItemOffsets;delete[] actual.mSoundNameData;
    std::printf("actual sound-name converter checked %u names\n",checked);return free;
}
struct RecordingBaa:JAUAudioArcInterpreter{
    JAUSoundNameTable& names;unsigned tables=0;Counts counts;
    explicit RecordingBaa(JAUSoundNameTable& value):names(value){}
    void readBSTN(const void* data,u32 size)override{
        ++tables;Buffer original;{galaxy::compat::HostAllocationScope reference;original.assign(static_cast<const u8*>(data),static_cast<const u8*>(data)+size);}
        try{names.init(data,size);}catch(const galaxy::assets::AssetError& error){std::fprintf(stderr,"original BSTN decode failed: %s\n",error.what());throw;}
        counts=compare(names,{data,size});require(!std::memcmp(data,original.data(),size),"original BSTN immutable");
    }
    void readWS(u32,const void*,u32)override{} void readBNK(u32,const void*)override{}
    void readBSC(const void*,u32)override{} void readBST(const void*,u32)override{}
    void readBMS(u32,const void*,u32)override{} void readBMS_fromArchive(u32)override{}
    void newVoiceBank(u32,u32)override{} void newDynamicSeqBlock(u32)override{}
    void readBSFT(const void*)override{} void readMaxSeCategory(int,int,int)override{}
    void beginBNKList(u32,u32)override{} void endBNKList()override{}
};
void corpus(ByteView bytes,JKRHeap* heap){
    const auto before=heap->getFreeSize();
    {galaxy::compat::HeapAllocationScope allocations(heap);JAUSoundNameTable names(true);RecordingBaa reader(names);
        require(reader.parse(bytes.data(),bytes.size())&&reader.tables==1,"original BAA dispatches one complete BSTN");const auto peak_free=converter(names,reader.counts,heap);
        std::printf("original BSTN sections=%u groups=%u items=%u names=%u heap_used=%d\n",reader.counts.sections,reader.counts.groups,reader.counts.items,reader.counts.nonnull,before-peak_free);
    }
}
}
int main(int argc,char** argv){
    alignas(64)static std::array<u8,16<<20> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");auto* root=JKRExpHeap::createRoot(1,false);require(root,"root");JKRFileLoader::initializeVolumeList();
    fixtures(root);index_collisions(root);const auto before=root->getTotalFreeSize();
    if(argc==2){
        std::ifstream file(argv[1],std::ios::binary|std::ios::ate);require(bool(file),"original SMR open");auto size=file.tellg();require(size>0&&size<32*1024*1024,"original SMR extent");Buffer data(static_cast<std::size_t>(size));file.seekg(0);require(bool(file.read(reinterpret_cast<char*>(data.data()),data.size())),"original SMR read");
        auto decoded=galaxy::assets::is_yaz0({data.data(),data.size()})?galaxy::assets::decompress_yaz0({data.data(),data.size()},32*1024*1024):galaxy::assets::Bytes(std::move(data));
        corpus(ByteView(decoded),root);require(root->getTotalFreeSize()==before,"expandable metadata allocations released");
        auto* solid=JKRSolidHeap::create(3<<20,root,false);require(solid,"audio-style solid heap");corpus(ByteView(decoded),solid);solid->destroy();require(root->getTotalFreeSize()==before,"solid metadata group released");
    }else require(argc==1,"usage: sound_names_test [SMR.szs]");
    require(root->check(),"heap invariants");root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena cleanup");std::puts("native bounded sound names and actual converter passed");
}
