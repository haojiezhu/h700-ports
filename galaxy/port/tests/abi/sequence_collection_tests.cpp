#include <JSystem/JAudio2/JAUSeqCollection.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include "compat/native_audio_resource.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace {
using Buffer = std::vector<u8>;
void require(bool condition,const char* message) { if (!condition) { std::fprintf(stderr,"sequence collection: %s\n",message); std::abort(); } }
void put(Buffer& bytes,std::size_t at,u32 value) { for(unsigned i=0;i<4;++i) bytes.at(at+i)=value>>(24-i*8); }
Buffer fixture() {
    Buffer b(48); b[0]='S'; b[1]='C'; b[3]=2;
    put(b,4,40); put(b,8,17); put(b,12,29); b[16]=0xff;
    put(b,17,2); put(b,21,16); put(b,25,35); put(b,29,0); b[35]=0xab;
    return b;
}
void fixtures() {
    JAUSeqCollection collection; JAISeqData output(reinterpret_cast<void*>(1),7);
    require(!collection.isValid() && !collection.getSeqData(0,0,&output),"uninitialized collection is empty");
    auto bytes=fixture(); const auto original=bytes;
    collection.init(bytes.data(),bytes.size());
    require(collection.isValid() && collection.mGroupNum==2 && collection.mFileSize==40,"native count and declared size exclude padding");
    require(collection.getSeqData(0,0,&output) && output.data==bytes.data() && output.offset==16,"unaligned table and prefix bytecode offset");
    require(collection.getSeqData(0,1,&output) && output.offset==35 && bytes==original,"canonical bytes remain intact");
    for (auto item : {std::pair<int,int>{-1,0},{0,-1},{2,0},{0,2},{1,0}})
        require(!collection.getSeqData(item.first,item.second,&output) && output.offset==35,"invalid or empty lookup preserves output");
    require(!collection.getSeqData(0,0,nullptr),"null output rejected");
    JAISeqDataRegion region{}; require(collection.getSeqDataRegion(&region) && region.addr==bytes.data() && region.size==40,"sequence region retains canonical base and declared length");
    for (unsigned size=0;size<40;++size) {
        bool rejected=false; try { collection.init(bytes.data(),size); } catch(const galaxy::assets::AssetError&) { rejected=true; }
        require(rejected && collection.mCollectionData==reinterpret_cast<const JAUSeqCollectionData*>(bytes.data()),"truncated reload preserves valid collection");
    }
    for (auto field : {4u,8u,12u,17u,21u,25u}) {
        auto bad=bytes; put(bad,field,UINT32_MAX); bool rejected=false;
        try { collection.init(bad.data(),bad.size()); } catch(const galaxy::assets::AssetError&) { rejected=true; }
        require(rejected,"bad metadata count or offset rejected");
    }
    auto bad=bytes;put(bad,21,17);bool rejected=false;
    try { collection.init(bad.data(),bad.size()); } catch(const galaxy::assets::AssetError&) { rejected=true; }
    require(rejected,"bytecode cannot point into metadata");
    { galaxy::compat::AudioResourceScope scope({bytes.data(),bytes.size()}); collection.init(bytes.data()); }
    require(collection.getSeqData(0,1,&output) && output.offset==35,"bounded BAA dispatch overload");
    auto alias=bytes;put(alias,12,17);collection.init(alias.data(),alias.size());
    require(collection.getSeqData(1,1,&output) && output.offset==35,"logical groups may share one metadata table");
    auto copied=bytes;
    { galaxy::compat::AudioResourceScope scope({bytes.data(),bytes.size()}); collection.init(copied.data(),copied.size()); }
    require(collection.getSeqData(0,0,&output) && output.data==copied.data(),"copied collection uses its explicit extent outside source scope");
    rejected=false;try { collection.init(reinterpret_cast<void*>(1)); } catch(const galaxy::assets::AssetError&) { rejected=true; }
    require(rejected,"unknown unsized pointer rejected before reading");
}
void corpus(const Buffer& bytes) {
    const galaxy::assets::ByteView view(bytes.data(),bytes.size());
    JAUSeqCollection collection; collection.init(bytes.data(),bytes.size()); unsigned entries=0;
    for (unsigned group=0;group<view.be16(2);++group) {
        const auto table=view.be32(8+group*4), count=view.be32(table);
        for (unsigned wave=0;wave<count;++wave) {
            JAISeqData output(nullptr,0);
            require(collection.getSeqData(group,wave,&output) && output.data==bytes.data() && output.offset==view.be32(table+4+wave*4),"every original sequence lookup matches canonical offsets"); ++entries;
        }
    }
    std::printf("original BSC groups=%u entries=%u declared=%u PASS\n",collection.mGroupNum,entries,collection.mFileSize);
}
}
int main(int argc,char** argv) {
    JKRFileLoader::initializeVolumeList();
    fixtures();
    if(argc==2) { std::ifstream in(argv[1],std::ios::binary);require(bool(in),"BSC input");Buffer bytes((std::istreambuf_iterator<char>(in)),{});corpus(bytes); }
    else require(argc==1,"usage: sequence_collection_test [BSC]");
    std::puts("bounded canonical sequence collection passed");
}
