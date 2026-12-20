#include "platform/embedded_assets.hpp"
#include "assets/bcsv.hpp"
#include "compat/native_heap.hpp"
#include "Game/System/PowerStarNumTable.hpp"
#include "Game/System/StoryProgressTable.hpp"
#include "Game/System/ErrorMessageArchive.hpp"
#include "Game/System/GalaxyNameSortTable.hpp"
#include "Game/System/GameDataConst.hpp"
#include "Game/System/ArchiveHolder.hpp"
#include "Game/Util/JMapInfo.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {
using namespace galaxy::platform;
using namespace galaxy::assets;
using Buffer=std::vector<u8>;
void require(bool value,const char* message) {if(!value){std::fprintf(stderr,"Embedded test failed: %s\n",message);std::abort();}}
void put16(Buffer& b,std::size_t p,u16 v){b[p]=v>>8;b[p+1]=v;}
void put32(Buffer& b,std::size_t p,u32 v){b[p]=v>>24;b[p+1]=v>>16;b[p+2]=v>>8;b[p+3]=v;}
u16 name_hash(const char* name){u16 hash=0;while(*name)hash=hash*3+*name++;return hash;}
Buffer table(std::size_t rows,std::size_t fields,std::size_t size,bool galaxy) {
    Buffer b(size);const auto start=16+12*fields,width=fields*4;
    put32(b,0,rows);put32(b,4,fields);put32(b,8,start);put32(b,12,width);
    const char* names[]={"name","PowerStarNum","GrandGalaxyNo","value3","value4","value5","value6"};
    for(std::size_t f=0;f<fields;++f){const auto at=16+12*f;put32(b,at,BcsvView::hash_name(names[f]));put32(b,at+4,0xffffffff);put16(b,at+8,f*4);b[at+11]=galaxy&&f==0?6:0;}
    if(galaxy){for(std::size_t r=0;r<rows;++r)put32(b,start+r*width+4,7);std::memcpy(b.data()+start+rows*width,"TestGalaxy",11);}
    return b;
}
Buffer archive(){
    Buffer b(cErrorMessageArchiveSize);const auto payload=b.size()-0xc0;
    put32(b,0,0x52415243);put32(b,4,b.size());put32(b,8,32);put32(b,12,0xa0);put32(b,16,payload);put32(b,20,payload);
    put32(b,0x20,1);put32(b,0x24,0x20);put32(b,0x28,3);put32(b,0x2c,0x30);put32(b,0x30,20);put32(b,0x34,0x70);put16(b,0x38,1);
    put32(b,0x40,0x524f4f54);put16(b,0x48,name_hash("root"));put16(b,0x4a,3);
    const char* names[]={".","..","dummy.bin"};const u32 offsets[]={5,7,10};
    for(unsigned i=0;i<3;++i){const auto at=0x50+i*20;put16(b,at,i==2?0:0xffff);put16(b,at+2,name_hash(names[i]));put32(b,at+4,((i==2?0x11:2)<<24)|offsets[i]);put32(b,at+8,i==1?0xffffffff:0);put32(b,at+12,i==2?4:16);}
    std::memcpy(b.data()+0x90,"root\0.\0..\0dummy.bin\0",20);put32(b,0xc0,0xdeadbeef);return b;
}
struct Fixture {
    std::string path;
    Fixture(){char name[]="/tmp/galaxy-embedded-XXXXXX";const auto* p=mkdtemp(name);require(p,"fixture directory");path=p;reset();}
    void write(const char* name,const Buffer& b){std::ofstream out(path+"/"+name,std::ios::binary);out.write(reinterpret_cast<const char*>(b.data()),b.size());require(bool(out),"write fixture");}
    void reset(){write("StoryProgressTable.bcsv",table(14,2,cStoryProgressTableSize,false));write("GalaxyInfoTable.bcsv",table(55,7,cPowerStarNumTableSize,true));write("ErrorMessageArchive.arc",archive());}
    ~Fixture(){for(const auto* n:{"StoryProgressTable.bcsv","GalaxyInfoTable.bcsv","ErrorMessageArchive.arc"})unlink((path+"/"+n).c_str());rmdir(path.c_str());}
};
void exercise(const char* directory,JKRExpHeap* heap,bool synthetic){
    const auto before=heap->getTotalFreeSize();
    EmbeddedAssets data(directory);start_embedded_assets(data);
    bool duplicate=false;try{start_embedded_assets(data);}catch(const std::logic_error&){duplicate=true;}require(duplicate,"duplicate startup rejected");
    require(getStoryProgressTable()==data.get(EmbeddedAsset::story_progress).data()&&getErrorMessageArchive()==data.get(EmbeddedAsset::error_messages).data(),"actual game accessors borrow installed storage");
    {
        BcsvView expected(data.get(EmbeddedAsset::galaxy_info));
        const auto name=expected.find_field("name"), stars=expected.find_field("PowerStarNum");require(name&&stars,"actual galaxy table fields");
        for(std::size_t row=0;row<expected.row_count();++row){
            const char* galaxy=expected.string_value(row,*name).data();
            std::size_t first=0;while(expected.string_value(first,*name)!=galaxy)++first;
            require(GalaxyNameSortTable::getGalaxySortIndex(galaxy)==static_cast<s32>(first),"actual galaxy sort selects first matching name");
            require(GameDataConst::getPowerStarNumToOpenGalaxy(galaxy)==static_cast<s32>(expected.unsigned_value(first,*stars)),"actual progression lookup");
        }
        JMapInfo story;require(story.attach(getStoryProgressTable(),cStoryProgressTableSize)&&story.getNumEntries()==14,"bounded story progression table");
    }
    {
        galaxy::compat::HeapAllocationScope allocations(heap);
        ArchiveHolder holder;
        auto* entry=holder.createAndAdd(const_cast<u8*>(getErrorMessageArchive()),cErrorMessageArchiveSize,heap,"ErrorMessageArchive.arc");
        require(holder.getArchive("ErrorMessageArchive.arc")==entry->mArchive,"actual bounded ArchiveHolder publication");
        require(entry->mArchive->countResource()>0,"actual error archive members");
        if(synthetic)require(ByteView(entry->mArchive->getResource("dummy.bin"),4).be32(0)==0xdeadbeef,"actual borrowed embedded member");
    }
    require(!JKRFileLoader::sVolumeList.getNumLinks(),"holder destruction unmounts borrowed embedded resources");
    stop_embedded_assets();
    require(heap->check()&&heap->getTotalFreeSize()==before,"embedded consumers release all game allocations");
}
void failures(Fixture& fixture){
    bool failed=false;try{(void)getPowerStarNumTable();}catch(const std::logic_error&){failed=true;}require(failed,"pre-start game access rejected");
    fixture.write("GalaxyInfoTable.bcsv",Buffer(5));
    failed=false;try{EmbeddedAssets invalid(fixture.path.c_str());}catch(const AssetError&){failed=true;}require(failed,"truncated embedded input rejected before publication");fixture.reset();
    auto bad=archive();put32(bad,0x28,0xffffffff);fixture.write("ErrorMessageArchive.arc",bad);
    failed=false;try{EmbeddedAssets invalid(fixture.path.c_str());}catch(const AssetError&){failed=true;}require(failed,"malformed archive rejected");fixture.reset();
    unlink((fixture.path+"/GalaxyInfoTable.bcsv").c_str());require(symlink("StoryProgressTable.bcsv",(fixture.path+"/GalaxyInfoTable.bcsv").c_str())==0,"fixture symlink");
    failed=false;try{EmbeddedAssets invalid(fixture.path.c_str());}catch(const AssetError&){failed=true;}require(failed,"symlink input rejected");unlink((fixture.path+"/GalaxyInfoTable.bcsv").c_str());fixture.reset();
    const pid_t child=fork();require(child>=0,"lifetime child");
    if(!child){auto* active=new EmbeddedAssets(fixture.path.c_str());start_embedded_assets(*active);delete active;_exit(99);}
    int status=0;require(waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT,"active storage destruction rejected");
}
}
int main(int argc,char** argv){
    void* storage=nullptr;require(posix_memalign(&storage,64,4*1024*1024)==0,"arena");require(galaxy::compat::configure_heap_arena(storage,4*1024*1024),"arena configuration");
    auto* heap=JKRExpHeap::createRoot(1,false);require(heap,"native heap");JKRFileLoader::initializeVolumeList();
    {Fixture fixture;failures(fixture);exercise(fixture.path.c_str(),heap,true);}
    for(int i=1;i<argc;++i)exercise(argv[i],heap,false);
    OSDestroyMutex(&JKRFileLoader::sVolumeListMutex);heap->destroy();std::free(storage);
    std::puts("Native embedded resources: lifecycle, actual game table lookups and bounded archive publication passed");
}
