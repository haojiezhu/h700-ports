#include <Game/AudioLib/AudRemixMgr.hpp>
#include <Game/RhythmLib/AudChordInfo.hpp>
#include <Game/RhythmLib/AudMePlayer.hpp>
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRSolidHeap.hpp>
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_heap.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace {
using Buffer=std::vector<u8>;
void require(bool ok,const char* reason){if(!ok){std::fprintf(stderr,"rhythm: %s\n",reason);std::abort();}}
void put16(Buffer& b,std::size_t p,u16 v){b[p]=v>>8;b[p+1]=v;}
void put32(Buffer& b,std::size_t p,u32 v){b[p]=v>>24;b[p+1]=v>>16;b[p+2]=v>>8;b[p+3]=v;}
u32 be32(const u8* p){return u32(p[0])<<24|u32(p[1])<<16|u32(p[2])<<8|p[3];}
u16 be16(const u8* p){return u16(p[0])<<8|p[1];}
struct Allocation {
    JKRHeap* heap;void* data;
    Allocation(JKRHeap* h,const Buffer& b):heap(h),data(h->alloc(b.size(),32)){require(data,"resource allocation");std::memcpy(data,b.data(),b.size());}
    ~Allocation(){heap->free(data);}
};
void chord_check(const AudChordTable& t,const u8* raw){
    const auto chords=be16(raw+12),scales=be16(raw+14);
    require(t.mChordCount==chords&&t.mScaleCount==scales,"native chord/scale counts");
    for(unsigned i=0;i<chords;++i)require(!std::memcmp(t.mChordPtr[i],raw+be32(raw+16+i*4),8),"chord byte fields");
    for(unsigned i=0;i<scales;++i){const auto* s=raw+be32(raw+16+chords*4+i*4);require(!std::memcmp(t.mScalePtr[i]->up,raw+be32(s),12)&&!std::memcmp(t.mScalePtr[i]->down,raw+be32(s+4),12),"scale note arrays");}
}
void params_check(const AudMePlayingParamsHolder& t,const u8* raw){
    require(t.mNumEntries==be32(raw),"ME count");
    const auto* entries=raw+be32(raw+4);const auto* names=raw+be32(raw+8);
    for(unsigned i=0;i<t.mNumEntries;++i){const auto* p=entries+i*8;const auto& n=t.mParams[i];
        require(n.mPriority==p[0]&&n.mChordVolume==p[1]&&n._2==p[2]&&n._3==p[3]&&n._4==be16(p+4)&&n._6==p[6]&&n._7==p[7],"native ME parameter fields");
        require(!std::strcmp(t.mNames[i],reinterpret_cast<const char*>(raw+be32(names+i*4))),"ME names");}
}
void fixtures(JKRHeap* heap){
    Buffer chord(80);put32(chord,4,0x43495453);put16(chord,12,1);put16(chord,14,1);put32(chord,16,24);put32(chord,20,32);put32(chord,32,40);put32(chord,36,52);
    for(unsigned i=0;i<8;++i)chord[24+i]=i+1;for(unsigned i=0;i<12;++i){chord[40+i]=i;chord[52+i]=11-i;}
    AudChordTable table;
    {Allocation a(heap,chord);require(table.setChordTableResource(a.data),"fixture chord load");chord_check(table,chord.data());require(!std::memcmp(a.data,chord.data(),chord.size()),"chord source immutable");
        require(table.setChordTableResource(a.data),"repeat canonical chord load");
        put32(chord,16,UINT32_MAX);std::memcpy(a.data,chord.data(),chord.size());require(!table.setChordTableResource(a.data)&&table.mChordCount==1,"invalid chord offset rejects transaction");}
    require(table.mChordPtr[0]->mBass==1&&table.mScalePtr[0]->up[11]==11,"native chord storage outlives input");
    require(!table.setChordTableResource(reinterpret_cast<void*>(1)),"unknown chord pointer rejected");
    Buffer me(80);put32(me,0,1);put32(me,4,16);put32(me,8,24);put32(me,24,32);me[16]=9;me[17]=127;put16(me,20,0x1234);std::memcpy(me.data()+32,"long-music-effect-name",23);
    AudMePlayingParamsHolder holder;
    {Allocation a(heap,me);holder.setResource(a.data);params_check(holder,me.data());require(!std::memcmp(a.data,me.data(),me.size()),"ME source immutable");
        put32(me,24,UINT32_MAX);std::memcpy(a.data,me.data(),me.size());bool failed=false;try{holder.setResource(a.data);}catch(const galaxy::assets::AssetError&){failed=true;}require(failed&&holder.mParams[0]._4==0x1234,"bad ME offset leaves old native table intact");}
    require(!std::strcmp(holder.mNames[0],"long-music-effect-name"),"owned native names outlive input");
    Buffer seq(32);put32(seq,0,2);put32(seq,4,16);put32(seq,8,UINT32_MAX);Allocation a(heap,seq);AudMeMgr manager;manager.setMeSeq(a.data);
    require(manager.getSeqStartPos(0)==16&&manager.getSeqStartPos(1)==-1&&manager.getSeqStartPos(2)==-1,"BE sequence positions and missing IDs");
    require(!std::memcmp(a.data,seq.data(),seq.size()),"sequence source remains canonical");manager.setMeSeq(nullptr);require(manager.getSeqStartPos(0)==-1,"sequence clear");
}
void remix_check(const AudRemixMgr& manager,const u8* raw,std::size_t size) {
    require(manager.mGroupCount==s32(be32(raw)),"remix group count");
    std::size_t at=4+4*manager.mGroupCount;
    for(s32 i=0;i<manager.mGroupCount;++i){
        const auto* group=manager.getRemixNoteGroupDataFromMelodyNo(i);
        require(group==manager.mGroups+i&&group->mIndex==i,"actual remix group lookup");
        require(at+8<=size,"reference group header");
        const auto tracks=be32(raw+at),notes=be32(raw+at+4);at+=8;
        require(group->mTrackCount==s32(tracks)&&group->mNoteCount==s32(notes),"remix note/track counts");
        for(unsigned n=0;n<notes;++n){require(at+4<=size&&group->_C[n]==be32(raw+at),"remix timing words");at+=4;}
        for(unsigned t=0;t<tracks;++t){
            require(at+4<=size&&u32(group->mRemixTracks[t]._0)==be32(raw+at),"remix track identities");at+=4;
            for(unsigned n=0;n<notes;++n){
                const auto& note=group->mRemixTracks[t]._4[n];require(at+16<=size,"reference note extent");
                require(u32(note._0)==be32(raw+at)&&u32(note._4)==be32(raw+at+4)&&u32(note._8)==be32(raw+at+8)&&u32(note._C)==be32(raw+at+12),"every native remix note field");at+=16;
            }
        }
    }
    require(!manager.getRemixNoteGroupDataFromMelodyNo(-1)&&!manager.getRemixNoteGroupDataFromMelodyNo(manager.mGroupCount),"invalid remix melody lookup");
}
void remix_fixtures(JKRHeap* heap) {
    Buffer bytes(96);put32(bytes,0,1);put32(bytes,4,42);put32(bytes,8,2);put32(bytes,12,2);put32(bytes,16,11);put32(bytes,20,UINT32_MAX);
    for(unsigned t=0;t<2;++t){const auto at=24+t*36;put32(bytes,at,t?123:0xfffffff9);for(unsigned n=0;n<8;++n)put32(bytes,at+4+n*4,n%2?UINT32_MAX-n:n+13*t);}
    AudRemixMgr manager(heap);require(manager.mGroupCount==0&&!manager.mGroups,"native remix starts empty");
    {
        Allocation input(heap,bytes);galaxy::compat::HeapAllocationScope allocations(heap);
        manager.setRemixSeqResource(input.data);remix_check(manager,bytes.data(),bytes.size());
        require(JKRHeap::findFromRoot(manager.mGroups)==heap&&JKRHeap::findFromRoot(manager.mGroups[0].mRemixTracks[0]._4)==heap,"remix metadata uses actual game allocation scope");
        require(!std::memcmp(input.data,bytes.data(),bytes.size()),"remix canonical source immutable");
        const auto* old=manager.mGroups;const auto old_note=old[0].mRemixTracks[1]._4[1]._C;
        for(const auto at:{0u,8u,12u}){
            auto invalid=bytes;put32(invalid,at,UINT32_MAX);std::memcpy(input.data,invalid.data(),invalid.size());
            bool rejected=false;try{manager.setRemixSeqResource(input.data);}catch(const galaxy::assets::AssetError&){rejected=true;}
            require(rejected&&manager.mGroups==old&&old[0].mRemixTracks[1]._4[1]._C==old_note,"bounded remix failure preserves prior metadata");
        }
        bool rejected=false;try{manager.setRemixSeqResource(reinterpret_cast<void*>(1));}catch(const galaxy::assets::AssetError&){rejected=true;}require(rejected,"unknown remix pointer rejected");
        std::memcpy(input.data,bytes.data(),bytes.size());manager.setRemixSeqResource(input.data);remix_check(manager,bytes.data(),bytes.size());
    }
    remix_check(manager,bytes.data(),bytes.size());
    Buffer empty(32);Allocation input(heap,empty);manager.setRemixSeqResource(input.data);require(manager.mGroupCount==0&&!manager.getRemixNoteGroupDataFromMelodyNo(0),"empty remix replaces old metadata");
}
galaxy::assets::Bytes read(const char* path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);require(bool(in),"archive open");auto n=in.tellg();require(n>0&&n<32*1024*1024,"archive size");Buffer b(static_cast<std::size_t>(n));in.seekg(0);require(bool(in.read(reinterpret_cast<char*>(b.data()),b.size())),"archive read");
    galaxy::assets::Bytes bytes(std::move(b));return galaxy::assets::is_yaz0(bytes)?galaxy::assets::decompress_yaz0(bytes,32*1024*1024):bytes;
}
void corpus(const char* chord_path,const char* me_path,const char* remix_path){
    unsigned chord_tables=0,params=0,sequences=0;
    {const auto bytes=read(chord_path);galaxy::assets::RarcView view{galaxy::assets::ByteView(bytes)};JKRMemArchive archive;require(archive.mountFixed(const_cast<u8*>(bytes.data()),bytes.size(),JKR_MEM_BREAK_FLAG_0),"actual chord archive mount");
        AudChordInfo info;info.init(&archive);
        AudChordTable table;for(const auto& entry:view.entries()){if(entry.is_directory())continue;auto* raw=static_cast<u8*>(archive.getResource(entry.id));require(raw,"actual chord member");Buffer before(raw,raw+entry.size);
            require(table.setChordTable(entry.id,&archive)&&table.mLoaded,"actual game chord wrapper");chord_check(table,before.data());
            require(info.loadChordInfo(entry.id,false),"actual chord-info load/reset path");
            for(int i=0;i<info.mTable.mChordCount;++i){require(info.setCurChord(i),"actual current chord selection");const auto* c=before.data()+be32(before.data()+16+i*4);require(info.getRoot()==c[1]&&info.getBassNote()==(c[0]==0x7f?c[1]:c[0]),"actual bass/root getters");}
            for(int i=0;i<info.mTable.mScaleCount;++i){require(info.setCurScale(i),"actual current scale selection");const auto* scale=before.data()+be32(before.data()+16+info.mTable.mChordCount*4+i*4);for(int n=0;n<12;++n)require(info.getScaleNoteUp(n)==before[be32(scale)+n]&&info.getScaleNoteDown(n)==before[be32(scale+4)+n],"actual scale getters");}
            require(info.loadChordInfo(entry.id,true),"actual reload preserving current indices");
            require(!std::memcmp(raw,before.data(),before.size()),"all original chord resources immutable");++chord_tables;}}
    {const auto bytes=read(me_path);JKRMemArchive archive;require(archive.mountFixed(const_cast<u8*>(bytes.data()),bytes.size(),JKR_MEM_BREAK_FLAG_0),"actual ME archive mount");
        auto* table=static_cast<u8*>(archive.getResource("metable.bmt"));auto* seq=static_cast<u8*>(archive.getResource("defaultme.bme"));require(table&&seq,"actual ME resources");
        Buffer before_table(table,table+archive.getResSize(table)),before_seq(seq,seq+archive.getResSize(seq));AudMePlayingParamsHolder holder;holder.setResource(table);params_check(holder,before_table.data());params=holder.mNumEntries;
        AudMeMgr manager;manager.setMeSeq(seq);sequences=be32(seq);for(unsigned i=0;i<sequences;++i){const auto v=be32(seq+4+i*4);require(manager.getSeqStartPos(i)==(v==UINT32_MAX?-1:static_cast<s32>(v)),"all actual sequence entry points");}
        require(!std::memcmp(table,before_table.data(),before_table.size())&&!std::memcmp(seq,before_seq.data(),before_seq.size()),"original ME inputs immutable");}
    if(remix_path){
        const auto bytes=read(remix_path);JKRMemArchive archive;require(archive.mountFixed(const_cast<u8*>(bytes.data()),bytes.size(),JKR_MEM_BREAK_FLAG_0),"original remix archive mount");
        auto* data=static_cast<u8*>(archive.getResource(u16(0)));require(data,"actual remix member");const auto size=archive.getResSize(data);Buffer original(data,data+size);
        AudRemixMgr manager(archive.mHeap);{galaxy::compat::HeapAllocationScope allocations(archive.mHeap);manager.setRemixSeqResource(data);}
        remix_check(manager,original.data(),original.size());require(!std::memcmp(data,original.data(),original.size()),"original remix remains canonical");
        std::printf("original remix groups=%d all track/timing/note fields and lookup checked\n",manager.mGroupCount);
    }
    std::printf("original rhythm tables=%u ME_params=%u sequence_positions=%u; native getter comparisons passed, no playback\n",chord_tables,params,sequences);
}
}
int main(int argc,char** argv){
    alignas(64)static std::array<u8,8<<20> arena;require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");auto* root=JKRExpHeap::createRoot(1,false);require(root,"root");JKRFileLoader::initializeVolumeList();
    fixtures(root);remix_fixtures(root);
    if((argc==4||argc==5)&&!std::strcmp(argv[1],"--corpus")) {
        corpus(argv[2],argv[3],argc==5?argv[4]:nullptr);
        const auto before=root->getTotalFreeSize();
        auto* solid=JKRSolidHeap::create(2<<20,root,false);require(solid,"actual audio-style solid heap");
        auto* previous=solid->becomeCurrentHeap();
        corpus(argv[2],argv[3],argc==5?argv[4]:nullptr);
        previous->becomeCurrentHeap();solid->destroy();
        require(root->getTotalFreeSize()==before,"solid audio archive group fully released");
        std::puts("original rhythm corpus passed in expandable and solid audio heaps");
    } else require(argc==1,"usage: rhythm_test [--corpus JaiChord.arc JaiMe.arc [JaiRemixSeq.arc]]");
    require(root->check()&&!JKRFileLoader::sVolumeList.getNumLinks(),"heap and volume lifetime");root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"arena release");std::puts("native rhythm resources passed");
}
