#include "compat/native_j3d_animation.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/J3DGraphLoader/J3DAnmLoader.hpp>
#include <JSystem/J3DGraphAnimator/J3DAnimation.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
namespace{
using Buffer=std::vector<u8>;
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"J3D animation: %s\n",why);std::abort();}}
void put16(Buffer& b,unsigned at,u16 v){b.at(at)=v>>8;b.at(at+1)=v;}
void put32(Buffer& b,unsigned at,u32 v){for(unsigned n=0;n<4;++n)b.at(at+n)=v>>(24-n*8);}
void putFloat(Buffer& b,unsigned at,float value){u32 bits;std::memcpy(&bits,&value,4);put32(b,at,bits);}
void fixture(JKRHeap* heap){
    Buffer b(192);put32(b,0,0x4a334431);put32(b,4,0x62636b31);put32(b,8,b.size());put32(b,12,1);
    const unsigned block=32;put32(b,block,0x414e4b31);put32(b,block+4,160);put16(b,block+10,60);put16(b,block+12,1);
    for(unsigned n=14;n<20;n+=2)put16(b,block+n,n==16?18:3);
    put32(b,block+20,36);put32(b,block+24,92);put32(b,block+28,104);put32(b,block+32,140);
    for(unsigned axis=0;axis<3;++axis)for(unsigned part=0;part<3;++part){auto at=block+36+axis*18+part*6;put16(b,at,part==1?2:1);put16(b,at+2,part==1?axis*6:axis);}
    for(unsigned n=0;n<3;++n){putFloat(b,block+92+n*4,float(n+1));put16(b,block+104+n*12,0);put16(b,block+106+n*12,(n+1)*10);put16(b,block+108+n*12,0);put16(b,block+110+n*12,10);put16(b,block+112+n*12,(n+1)*10+20);put16(b,block+114+n*12,0);putFloat(b,block+140+n*4,float(n+4));}
    auto padding=b;put32(padding,block+4,164);
    auto native=galaxy::compat::native_animation_resource({padding.data(),padding.size()});
    u32 bounded;std::memcpy(&bounded,static_cast<const u8*>(native->data())+block+4,4);
    require(bounded==160&&padding[block+7]==164,"final block padding is bounded without changing input");
    for(unsigned kind=0;kind<3;++kind){
        auto bad=padding;
        if(kind==0)put32(bad,block+4,192);
        if(kind==1)put32(bad,12,2);
        if(kind==2){bad.resize(180);put32(bad,8,bad.size());}
        bool rejected=false;try{(void)galaxy::compat::native_animation_resource({bad.data(),bad.size()});}
        catch(const galaxy::assets::AssetError&){rejected=true;}
        require(rejected,"padding tolerance must not allow missing samples or incomplete non-final blocks");
    }
    auto* source=heap->alloc(b.size(),32);require(source,"source allocation");std::memcpy(source,b.data(),b.size());
    auto* animation=J3DAnmLoaderDataBase::load(source);require(animation&&animation->getKind()==8&&animation->getFrameMax()==60,"real SDK loader native header");
    heap->free(source); // Native metadata and samples own their lifetime independently.
    J3DTransformInfo transform{};static_cast<J3DAnmTransformKey*>(animation)->getTransform(0,&transform);
    require(transform.mScale.x==1&&transform.mScale.y==2&&transform.mScale.z==3,"all original scale axes");
    require(transform.mRotation.x==10&&transform.mRotation.y==20&&transform.mRotation.z==30,"all original rotation axes");
    require(transform.mTranslate.x==4&&transform.mTranslate.y==5&&transform.mTranslate.z==6,"all original translation axes");
    animation->setFrame(5);static_cast<J3DAnmTransformKey*>(animation)->getTransform(0,&transform);require(transform.mRotation.x==20&&transform.mRotation.y==30&&transform.mRotation.z==40,"signed integer Hermite midpoint");delete animation;
    const auto before=heap->getTotalFreeSize();
    for(unsigned pass=0;pass<3;++pass){
        {
            galaxy::compat::HeapAllocationScope game(heap);
            auto* input=heap->alloc(b.size(),32);require(input,"arena animation input");std::memcpy(input,b.data(),b.size());
            auto* a=J3DAnmLoaderDataBase::load(input);heap->free(input);
            auto* owner=static_cast<galaxy::compat::NativeAnimationResource*>(a->mNativeStorage.get());
            require(owner->mHeap==heap&&!JKRHeap::findFromRoot(owner->words.data()),
                    "animation has a scene disposer with payload outside the fixed game heap");
            J3DTransformInfo value{};a->setFrame(5);static_cast<J3DAnmTransformKey*>(a)->getTransform(0,&value);
            require(value.mScale.x==1&&value.mRotation.x==20&&value.mTranslate.z==6,
                    "host animation payload preserves original sample values after input release");
        }
        heap->freeAll();require(heap->getTotalFreeSize()==before,"animation scene disposal restores game arena");
    }
}
void vertex_fixture(JKRHeap* heap){
    Buffer b(160);put32(b,0,0x4a334431);put32(b,4,0x62786131);put32(b,8,b.size());put32(b,12,1);const unsigned block=32;
    put32(b,block,0x56434631);put32(b,block+4,128);put16(b,block+10,1);
    for(unsigned at=12;at<24;at+=2)put16(b,block+at,1);
    for(unsigned group=0;group<2;++group){put32(b,block+24+group*4,64+group*16);put32(b,block+32+group*4,96+group*8);put32(b,block+40+group*4,112+group*4);
        for(unsigned channel=0;channel<4;++channel)put16(b,block+64+group*16+channel*4,1);
        put16(b,block+96+group*8,2);put16(b,block+112+group*4,3+group*4);put16(b,block+114+group*4,5+group*4);
    }
    for(unsigned channel=0;channel<4;++channel){put32(b,block+48+channel*4,120+channel);b[block+120+channel]=channel==3?255:(channel+1)*17;}
    auto* memory=heap->alloc(b.size(),32);std::memcpy(memory,b.data(),b.size());auto* animation=J3DAnmLoaderDataBase::load(memory);require(!std::memcmp(memory,b.data(),b.size()),"vertex-color canonical bytes unchanged");heap->free(memory);
    auto* vertex=static_cast<J3DAnmVtxColorFull*>(animation);require(vertex->getKind()==14,"actual vertex-color loader");
    for(unsigned group=0;group<2;++group){const auto& indices=vertex->mAnmVtxColorIndexData[group][0];const auto* values=static_cast<const u16*>(indices.mpData);require(indices.mNum==2&&values[0]==3+group*4&&values[1]==5+group*4,"wire eight-byte index record becomes native pointer record");GXColor color{};vertex->getColor(group,0,&color);require(color.r==17&&color.g==34&&color.b==51&&color.a==255,"actual vertex-color sample consumer");}delete animation;
    for(unsigned kind=0;kind<3;++kind){auto bad=b;if(kind==0)put32(bad,block+24,UINT32_MAX);if(kind==1)put32(bad,8,bad.size()+1);if(kind==2)put32(bad,block+100,UINT32_MAX);
        const auto free=heap->getTotalFreeSize();memory=heap->alloc(bad.size(),32);std::memcpy(memory,bad.data(),bad.size());bool rejected=false;
        {galaxy::compat::HeapAllocationScope scope(heap);try{auto* invalid=J3DAnmLoaderDataBase::load(memory);delete invalid;}catch(const galaxy::assets::AssetError&){rejected=true;}}
        heap->free(memory);require(rejected&&heap->getTotalFreeSize()==free,"invalid offset/extent/index fails without leaking heap allocations");
    }
}
void corpus(JKRHeap* heap,const char* path){
    std::ifstream file(path,std::ios::binary);require(bool(file),"original animation archive");Buffer source{std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};
    auto owner=galaxy::assets::Bytes(std::move(source));if(galaxy::assets::is_yaz0(owner))owner=galaxy::assets::decompress_yaz0(owner,32<<20);
    const galaxy::assets::RarcView archive{galaxy::assets::ByteView(owner)};unsigned count=0;
    for(std::size_t i=0;i<archive.entries().size();++i){
        if(archive.entries()[i].is_directory())continue;auto bytes=archive.file(i);
        if(bytes.size()<32||bytes.be32(0)!=0x4a334431)continue;
        switch(bytes.be32(4)){case 0x62636b31:case 0x62636131:case 0x62746b31:case 0x62726b31:case 0x62747031:case 0x62766131:case 0x62706b31:case 0x62706131:case 0x626c6b31:case 0x626c6131:case 0x62786b31:case 0x62786131:break;default:continue;}
        std::printf("loading %s\n",std::string(archive.entry_name(i)).c_str());std::fflush(stdout);
        auto* memory=heap->alloc(bytes.size(),32);require(memory,"corpus source allocation");std::memcpy(memory,bytes.data(),bytes.size());
        auto* animation=J3DAnmLoaderDataBase::load(memory);require(animation,"actual corpus animation consumer");
        require(!std::memcmp(memory,bytes.data(),bytes.size()),"canonical animation bytes unchanged");heap->free(memory);
        if(animation->getKind()==8&&bytes.be16(32+12)){J3DTransformInfo transform;static_cast<J3DAnmTransformKey*>(animation)->getTransform(0,&transform);}
        delete animation;++count;
    }
    require(count,"archive contains animations");std::printf("original archive %s: %u native animations loaded\n",path,count);
}
}
int main(int argc,char** argv){
    alignas(64)static u8 arena[8<<20];require(galaxy::compat::configure_heap_arena(arena,sizeof(arena)),"arena");auto* heap=JKRExpHeap::createRoot(-1,false);OSInitMutex(&JKRFileLoader::sVolumeListMutex);
    fixture(heap);vertex_fixture(heap);for(int i=1;i<argc;++i)corpus(heap,argv[i]);heap->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"teardown");std::puts("native J3D animation loader, transform samples and owned lifetime passed");
}
