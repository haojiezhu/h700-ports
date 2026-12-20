#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include "platform/native_dvd.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include <Game/System/ArchiveHolder.hpp>
#include <Game/System/ResourceHolder.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <JSystem/JKernel/JKRFileFinder.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
namespace MR {
JKRHeap* getHeapNapa(const JKRHeap* heap) { return const_cast<JKRHeap*>(heap); }
JKRHeap* getHeapGDDR3(const JKRHeap* heap) { return const_cast<JKRHeap*>(heap); }
bool isEqualStringCase(const char* a, const char* b) { return !strcasecmp(a, b); }
}
namespace {
using Buffer = std::vector<u8>;
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "Archive test failed: %s\n", reason); std::abort(); }
}
void put16(Buffer& data, std::size_t at, u16 value) { data.at(at)=value>>8;data.at(at+1)=value; }
void put32(Buffer& data, std::size_t at, u32 value) { for(unsigned i=0;i<4;++i)data.at(at+i)=value>>(24-8*i); }
u16 hash(const std::string& name) { u16 h=0;for(signed char c:name)h=3*h+c;return h; }
Buffer fixture() {
    const std::vector<std::string> names={"root",".","..","hello.bin","sub","comp.bin","ad","ba","empty.bin","table.bcsv","yay.bin"};
    Buffer strings;std::vector<u32> offsets;
    for(const auto& name:names){offsets.push_back(strings.size());strings.insert(strings.end(),name.begin(),name.end());strings.push_back(0);}
    constexpr u32 files=12,dir_table=0x40,file_table=0x60;
    const u32 strings_at=file_table+20*files;
    const u32 data_at=(strings_at+strings.size()+31)&~31u;
    Buffer data(data_at+0xa0);
    put32(data,0,0x52415243);put32(data,4,data.size());put32(data,8,0x20);put32(data,12,data_at-0x20);
    put32(data,16,0xa0);put32(data,20,0xa0);
    put32(data,0x20,2);put32(data,0x24,0x20);put32(data,0x28,files);put32(data,0x2c,file_table-0x20);
    put32(data,0x30,strings.size());put32(data,0x34,strings_at-0x20);put16(data,0x38,301);
    put32(data,dir_table,0x524f4f54);put32(data,dir_table+4,offsets[0]);put16(data,dir_table+8,hash(names[0]));put16(data,dir_table+10,8);
    put32(data,dir_table+16,0x53554220);put32(data,dir_table+20,offsets[4]);put16(data,dir_table+24,hash(names[4]));put16(data,dir_table+26,4);put32(data,dir_table+28,8);
    const auto entry=[&](u32 i,u16 id,u32 name,u8 flags,u32 offset,u32 size){
        const auto at=file_table+20*i;put16(data,at,id);put16(data,at+2,hash(names[name]));
        put32(data,at+4,(u32(flags)<<24)|offsets[name]);put32(data,at+8,offset);put32(data,at+12,size);put32(data,at+16,0xdeadbeef);
    };
    entry(0,0xffff,1,2,0,16);entry(1,0xffff,2,2,0xffffffff,16);entry(2,300,3,0x11,0,4);entry(3,0xffff,4,2,1,16);
    entry(4,5,5,0x95,0x20,20);entry(5,4,6,0x11,0x40,1);entry(6,9,7,0x11,0x41,1);entry(7,65534,8,0x11,0x60,0);
    entry(8,0xffff,1,2,1,16);entry(9,0xffff,2,2,0,16);entry(10,17,9,0x11,0,4);entry(11,18,10,0x15,0x80,16);
    std::memcpy(data.data()+strings_at,strings.data(),strings.size());
    put32(data,data_at,0xdeadbeef);std::memcpy(data.data()+data_at+0x20,"Yaz0",4);put32(data,data_at+0x24,3);
    data[data_at+0x30]=0xe0;std::memcpy(data.data()+data_at+0x31,"abc",3);data[data_at+0x40]='A';data[data_at+0x41]='B';
    std::memcpy(data.data()+data_at+0x80,"Yay0",4);put32(data,data_at+0x84,5);
    return data;
}
void contract(JKRExpHeap* heap) {
    const auto before=heap->getTotalFreeSize();
    const u8 float_bytes[]={0,0xc0,0x20,0,0};
    require(galaxy::assets::ByteView(float_bytes,sizeof(float_bytes)).be_float(1)==-2.5f, "unaligned borrowed big-endian float");
    auto raw=fixture();const auto original=raw;
    Buffer unaligned(raw.size()+1);std::copy(raw.begin(),raw.end(),unaligned.begin()+1);
    auto* archive=new(heap,0)JKRMemArchive;
    require(!archive->mountFixed(reinterpret_cast<void*>(1),JKR_MEM_BREAK_FLAG_0),"unknown pointer rejected without header read");
    require(archive->mountFixed(unaligned.data()+1,raw.size(),JKR_MEM_BREAK_FLAG_0),"bounded unaligned borrowed mount");
    require(archive->mMemoryIdentity==unaligned.data()+1&&archive->mEntryNum==-1,"full-width memory identity");
    auto stats=galaxy::compat::archive_memory_stats(*archive);
    require(stats.source_bytes==raw.size()&&!stats.owned_source_bytes&&!stats.cached_bytes,"borrowed source has no full archive copy");
    require(stats.metadata_bytes>sizeof(JKRArchive::RarcHeader)+12*sizeof(JKRArchive::SDIFileEntry),"decoded native metadata counted");
    require(archive->mFiles[2].mFileData==nullptr&&archive->mFiles[2].mFileID==300,"serialized cache slot ignored");
    const auto view_free=heap->getTotalFreeSize();
    const auto original_view=galaxy::compat::original_archive_resource(*archive,300);
    require(original_view.size()==4&&original_view.be32(0)==0xdeadbeef&&!archive->mFiles[2].mFileData&&heap->getTotalFreeSize()==view_free,"bounded original view neither caches nor allocates");
    for(const auto id:{u16(5),u16(65535)}){
        bool rejected=false;try{galaxy::compat::original_archive_resource(*archive,id);}catch(const galaxy::assets::AssetError&){rejected=true;}
        require(rejected,"compressed or missing original member rejected");
    }
    auto* resource=static_cast<u8*>(archive->getResource("/HELLO.BIN"));
    require(resource&&reinterpret_cast<std::uintptr_t>(resource)%32==0&&!std::memcmp(resource,"\xde\xad\xbe\xef",4),"raw member snapshot and32-byte alignment");
    require(JKRHeap::findFromRoot(resource)==heap,"cache belongs to selected game heap");
    require(archive->getResource(u16(300))==resource&&archive->getIdxResource(2)==resource,"sparse ID and index identity");
    require(!archive->getResource(u16(65000))&&!archive->getResource(u16(0xffff)),"out-of-range ID lookup bounded");
    require(galaxy::compat::resolve_native_resource_size(resource)==4 && !galaxy::compat::resolve_native_resource_size(resource+1), "resource resolver exposes exact extent only");
    require(archive->getResSize(resource)==4&&archive->getExpandedResSize(resource)==4,"member extent");
    require(archive->getResSize(nullptr)==-1&&!archive->findPtrResource(nullptr),"null is not an uncached resource");
    require(!archive->getIdxResource(0)&&!archive->getResource("sub")&&!archive->getIdxResource(12),"directories and invalid indexes are not resources");
    require(*static_cast<char*>(archive->getResource(0,"ad"))=='A'&&*static_cast<char*>(archive->getResource(QUESTIONMARK_MAGIC,"ba"))=='B',"equal-hash names remain distinct");
    require(archive->getResource(0x53554220,"table.bcsv")&& !archive->getResource(0x4e4f5045,"table.bcsv"),"directory type lookup");
    require(archive->becomeCurrent("/sub")&&archive->getResource("./table.bcsv")&&archive->getResource("../hello.bin"),"current directory dot and parent traversal");
    require(!archive->becomeCurrent("/..")&&!archive->getResource("/sub//table.bcsv")&&!archive->getResource("/sub/../../hello.bin"),"invalid traversal fails");
    require(archive->countFile("/")==8&&archive->countFile("/sub")==4&&archive->countResource()==7,"file and directory counts");
    auto* finder=archive->getFirstFile("/sub");require(finder&&finder->mFileIsFolder&&finder->mFileID==0xffff,"actual finder first entry");
    unsigned found=0;while(finder->mHasMoreFiles){++found;finder->findNextFile();}require(found==4,"actual finder exhausts exact directory");delete finder;
    require(archive->becomeCurrent("/"),"restore current directory");
    require(ResourceHolder::count(archive,nullptr,nullptr)==7,"actual resource-holder recursive file count from null root");
    require(ResourceHolder::count(archive,".bin",nullptr)==4&&ResourceHolder::count(archive,".bcsv",nullptr)==1,
            "actual resource-holder nested extension counts");
    require(ResourceHolder::count(archive,".bcsv","/sub")==1,"actual resource-holder explicit directory");
    require(ResourceHolder::count(archive,nullptr,"/")==7,"actual resource-holder slash root joins once");
    const auto before_missing=heap->getTotalFreeSize();bool missing=false;
    try{(void)ResourceHolder::count(archive,nullptr,"/absent");}catch(const std::runtime_error&){missing=true;}
    require(missing&&heap->getTotalFreeSize()==before_missing,"missing resource directory fails without retaining a finder");
    auto* compressed=archive->getResource("comp.bin");require(compressed&&archive->getResSize(compressed)==20&&archive->getExpandedResSize(compressed)==3,"compressed raw vs expanded extents");
    std::array<u8,8> destination;destination.fill(0xa5);
    require(archive->readResource(destination.data()+1,2,"comp.bin")==2&&!std::memcmp(destination.data()+1,"ab",2)&&destination[0]==0xa5&&destination[3]==0xa5,"bounded Yaz0 read after getResource");
    static_cast<u8*>(compressed)[0]='X';resource[0]=0;
    require(original_view.be32(0)==0xdeadbeef,"original view remains independent of mutable cache");
    require(archive->readResource(destination.data(),4,u16(300))==4&&destination[0]==0xde,"readResource reads immutable source after cache mutation");
    require(archive->readResource(destination.data(),8,"comp.bin")==3&&!std::memcmp(destination.data(),"abc",3),"compressed reads independent of mutable cache");
    auto* yay=archive->getResource("sub/yay.bin");require(yay&&archive->getExpandedResSize(yay)==UINT32_MAX&&archive->readResource(destination.data(),8,"sub/yay.bin")==0,"unsupported Yay0 explicit failure");
    require(archive->getResource("empty.bin")&&archive->getResSize(archive->getResource("empty.bin"))==0,"empty file has distinct nonnull cache");
    require(galaxy::compat::resolve_native_resource_size(archive->getResource("empty.bin"))==0,
            "empty resource retains exact zero extent instead of allocation capacity");
    require(JKRFileLoader::getGlbResource("hello.bin",nullptr)==resource,"actual volume resource lookup");
    auto* duplicate=new(heap,0)JKRMemArchive;const auto refs=archive->_34;
    require(!duplicate->mountFixed(unaligned.data()+1,raw.size(),JKR_MEM_BREAK_FLAG_0)&&archive->_34==refs,"duplicate memory mount does not leak reference");delete duplicate;
    require(archive->detachResource(resource)&&archive->getResSize(resource)==-1,"detach transfers member ownership");
    auto* fresh=archive->getResource("hello.bin");require(fresh!=resource&&*static_cast<u8*>(fresh)==0xde,"detached cache replaced from original bytes");
    require(archive->removeResource(fresh)&&!archive->removeResource(fresh),"remove frees owned cache once");
    archive->removeResourceAll();require(!galaxy::compat::archive_memory_stats(*archive).cached_bytes,"remove all releases snapshots");
    require(std::equal(original.begin(),original.end(),unaligned.begin()+1),"original archive bytes immutable including disk cache placeholders");
    require(!archive->getResource(std::string(1024,'x').c_str()),"overlong query bounded");
    archive->unmount();require(!JKRFileLoader::sCurrentVolume&&!JKRFileLoader::sVolumeList.getNumLinks(),"actual unmount clears volume state");
    require(resource[0]==0,"detached storage survives unmount");JKRHeap::free(resource,heap);
    require(heap->getTotalFreeSize()==before&&heap->check(),"borrowed mount returns all native allocations");
}
void prepared_cache(JKRExpHeap* heap) {
    const auto before=heap->getTotalFreeSize();
    auto raw=fixture();const auto original=raw;
    auto* parent=JKRExpHeap::create(64*1024,heap,false);require(parent,"cache parent");
    auto* archive=new(parent,0)JKRMemArchive;
    require(archive->mountFixed(raw.data(),raw.size(),JKR_MEM_BREAK_FLAG_0),"cache fixture mount");
    auto other_bytes=raw;
    auto* other_heap=JKRExpHeap::create(65536,heap,false);require(other_heap,"unrelated cache owner");
    auto* other=new(other_heap,0)JKRMemArchive;
    require(other->mountFixed(other_bytes.data(),other_bytes.size(),JKR_MEM_BREAK_FLAG_0),"unrelated archive mounted");
    galaxy::compat::materialize_heap_archive_resources(parent);
    require(galaxy::compat::archive_memory_stats(*other).cached_bytes==0,"heap preparation skips other archive owners");
    const auto ready=parent->getTotalFreeSize();
    galaxy::compat::materialize_archive_resources(*archive);
    require(parent->getTotalFreeSize()==ready,"cache preparation is idempotent");
    auto* child=JKRExpHeap::create(UINT32_MAX,parent,false);require(child,"consume remaining parent storage");
    require(parent->getMaxAllocatableSize(32)==0,"parent exhausted as in JAU section split");
    const galaxy::assets::RarcView expected(galaxy::assets::ByteView(raw.data(),raw.size()));
    unsigned count=0;
    for(unsigned i=0;i<archive->mInfoBlock->mNrFiles;++i){
        if(!(archive->mFiles[i].mFlag&JKRArchive::FILE_FLAG_FILE))continue;
        const auto source=expected.file(i);auto* actual=archive->getIdxResource(i);
        require(actual&&archive->getResSize(actual)==s32(source.size())&&!std::memcmp(actual,source.data(),source.size()),"all prepared members available after parent split");++count;
    }
    require(count==7&&raw==original,"nested, sparse and empty files cached without source mutation");
    child->destroy();archive->unmount();parent->destroy();other->unmount();other_heap->destroy();
    require(heap->getTotalFreeSize()==before&&heap->check(),"prepared cache restores parent heap");
}
void ownership(JKRExpHeap* heap) {
    const auto raw=fixture();const auto before=heap->getTotalFreeSize();
    void* memory=JKRHeap::alloc(raw.size(),32,heap);std::memcpy(memory,raw.data(),raw.size());
    auto* archive=new(heap,0)JKRMemArchive;
    require(!archive->mountFixed(static_cast<u8*>(memory)+32,JKR_MEM_BREAK_FLAG_0),"interior allocation is not a trusted source");
    require(archive->mountFixed(memory,JKR_MEM_BREAK_FLAG_1),"exact allocation legacy owned mount");
    require(galaxy::compat::archive_memory_stats(*archive).owned_source_bytes>=raw.size(),"owned input accounted");
    archive->unmount();require(heap->getTotalFreeSize()==before,"owned source released at unmount");
    auto* child=JKRExpHeap::create(64*1024,heap,false);require(child,"secondary heap");
    const auto child_before=child->getTotalFreeSize();
    auto* selected=new(child,0)JKRMemArchive;
    require(selected->mountFixed(const_cast<u8*>(raw.data()),raw.size(),JKR_MEM_BREAK_FLAG_0),"explicit owner selected independently of current heap");
    require(selected->mHeap==child&&JKRHeap::findFromRoot(selected->mFiles)==child&&JKRHeap::findFromRoot(selected->getResource("hello.bin"))==child,"metadata and cache use actual archive owner");
    selected->unmount();require(child->getTotalFreeSize()==child_before,"selected heap restored");child->destroy();
    require(heap->getTotalFreeSize()==before,"parent heap restored");
    {
        ArchiveHolderArchiveEntry entry(const_cast<u8*>(raw.data()), raw.size(), heap, "ErrorMessageArchive.arc");
        require(entry.mArchive && !std::strcmp(entry.mArchiveName, "ErrorMessageArchive.arc") && entry.mArchive->getResource("hello.bin"), "actual bounded ArchiveHolder caller");
    }
    bool failed = false;
    try { ArchiveHolderArchiveEntry invalid(reinterpret_cast<void*>(1), heap, "invalid.arc"); }
    catch (const std::runtime_error&) { failed = true; }
    require(failed && !JKRFileLoader::sVolumeList.getNumLinks() && heap->getTotalFreeSize()==before, "ArchiveHolder failure does not retain a false mounted archive");
    {
        auto outer = raw;
        const auto data_offset = galaxy::assets::ByteView(outer.data(), outer.size()).be32(12) + 32;
        outer.resize(data_offset + raw.size());
        put32(outer, 4, outer.size()); put32(outer, 16, raw.size()); put32(outer, 20, raw.size());
        put32(outer, 0x60 + 2 * 20 + 12, raw.size());
        std::memcpy(outer.data() + data_offset, raw.data(), raw.size());
        auto* parent = new(heap,0)JKRMemArchive;
        require(parent->mountFixed(outer.data(), outer.size(), JKR_MEM_BREAK_FLAG_0), "parent archive");
        auto* member = parent->getResource("hello.bin");
        auto* nested = new(heap,0)JKRMemArchive;
        require(!nested->mountFixed(member, JKR_MEM_BREAK_FLAG_1), "nested member ownership cannot be stolen");
        require(nested->mountFixed(member, JKR_MEM_BREAK_FLAG_0) && nested->getResource("hello.bin"), "actual StageFileLoader-style nested resource mount");
        nested->unmount(); parent->unmount();
        require(heap->getTotalFreeSize()==before, "nested borrowed lifetime restores heap");
    }
    {
        auto* closed = JKRExpHeap::create(8192, heap, false); require(closed, "sealed loader heap");
        while (closed->getMaxAllocatableSize(16) >= 16)
            require(closed->alloc(closed->getMaxAllocatableSize(16), 16), "exhaust loader heap");
        const auto remaining = closed->getFreeSize();
        auto* selected = new(heap, 0) JKRMemArchive;
        {
            galaxy::compat::HeapAllocationScope allocations(closed);
            require(selected->mountFixed(const_cast<u8*>(raw.data()), raw.size(), JKR_MEM_BREAK_FLAG_0),
                    "archive parser does not allocate in sealed loader heap");
            require(JKRHeap::findFromRoot(selected->mFiles) == heap && selected->getResource("hello.bin"),
                    "persistent archive metadata and cache keep their selected owner");
            selected->unmount();
        }
        require(closed->getFreeSize() == remaining, "transient parsing consumes no loader heap space");
        closed->destroy();
        require(heap->check() && heap->getTotalFreeSize() == before, "sealed-loader mount teardown restores archive heap");
    }
    for(u32 length:{0u,31u,63u,static_cast<u32>(raw.size()-1)}){
        auto* invalid=new(heap,0)JKRMemArchive;require(!invalid->mountFixed(const_cast<u8*>(raw.data()),length,JKR_MEM_BREAK_FLAG_0),"truncated input fails");delete invalid;
    }
    {
        auto* tiny = JKRExpHeap::create(1024, heap, false); require(tiny, "small heap");
        const auto free = tiny->getTotalFreeSize();
        auto* limited = new(tiny,0)JKRMemArchive; require(limited, "small archive object");
        require(!limited->mountFixed(const_cast<u8*>(raw.data()), raw.size(), JKR_MEM_BREAK_FLAG_0), "metadata allocation failure is explicit");
        delete limited; require(tiny->check() && tiny->getTotalFreeSize()==free, "partial metadata allocation rollback"); tiny->destroy();
    }
    auto bad=raw;put32(bad,0x28,0xffffffff);auto* invalid=new(heap,0)JKRMemArchive;
    require(!invalid->mountFixed(bad.data(),bad.size(),JKR_MEM_BREAK_FLAG_0),"bad table count rejected");delete invalid;
    require(heap->getTotalFreeSize()==before&&heap->check(),"failed mount rollback complete");
}
struct DiscFixture {
    std::string path;Buffer fst;Buffer raw;
    DiscFixture():fst(36+15),raw(fixture()) {
        char temp[]="/tmp/galaxy-archive-XXXXXX";const auto* dir=mkdtemp(temp);require(dir,"disc fixture directory");path=dir;
        std::ofstream out(path+"/test.arc",std::ios::binary);out.write(reinterpret_cast<const char*>(raw.data()),raw.size());out.close();
        Buffer encoded(16);std::memcpy(encoded.data(),"Yaz0",4);put32(encoded,4,raw.size());
        for(std::size_t i=0;i<raw.size();i+=8){encoded.push_back(0xff);encoded.insert(encoded.end(),raw.begin()+i,raw.begin()+std::min(raw.size(),i+8));}
        std::ofstream compressed(path+"/zip.arc",std::ios::binary);compressed.write(reinterpret_cast<const char*>(encoded.data()),encoded.size());compressed.close();
        constexpr char names[]="\0test.arc\0zip.arc\0";fst.resize(36+sizeof(names));std::memcpy(fst.data()+36,names,sizeof(names));
        put32(fst,0,0x01000000);put32(fst,8,3);put32(fst,12,1);put32(fst,20,raw.size());put32(fst,24,10);put32(fst,32,encoded.size());
    }
    ~DiscFixture(){unlink((path+"/test.arc").c_str());unlink((path+"/zip.arc").c_str());rmdir(path.c_str());}
};
void disc(JKRExpHeap* heap) {
    DiscFixture fixture;galaxy::platform::DiscFilesystem fs(galaxy::assets::Bytes(fixture.fst),fixture.path.c_str());
    galaxy::platform::start_native_dvd(fs);DVDInit();const auto before=heap->getTotalFreeSize();
    auto* first=JKRArchive::mount("/test.arc",JKRArchive::MOUNT_MODE_MEM,heap,JKRArchive::MOUNT_DIRECTION_1);
    require(first&&first->getResource("hello.bin"),"actual disc FST memory mount");
    auto* same=JKRArchive::mount(1,JKRArchive::MOUNT_MODE_MEM,heap,JKRArchive::MOUNT_DIRECTION_1);require(same==first&&first->_34==2,"disc repeated mount reference");
    require(!JKRArchive::mount(1,JKRArchive::MOUNT_MODE_DVD,heap,JKRArchive::MOUNT_DIRECTION_1),"unsupported mode cannot reuse MEM archive");
    same->unmount();require(first->_34==1,"first unmount retains reference");first->unmount();
    auto* zipped=JKRArchive::mount("/zip.arc",JKRArchive::MOUNT_MODE_MEM,heap,JKRArchive::MOUNT_DIRECTION_1);
    require(zipped&&zipped->getResSize(zipped->getResource(u16(300)))==4,"outer Yaz0 disc archive");zipped->unmount();
    require(heap->getTotalFreeSize()==before&&heap->check(),"disc mount allocations restored");galaxy::platform::stop_native_dvd();
}
void corpus(JKRExpHeap* heap,const char* fst_path,const char* files_path) {
    std::ifstream input(fst_path,std::ios::binary|std::ios::ate);require(bool(input),"corpus FST");const auto size=input.tellg();
    Buffer bytes(static_cast<std::size_t>(size));input.seekg(0);require(bool(input.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"read FST");
    galaxy::platform::DiscFilesystem fs(galaxy::assets::Bytes(std::move(bytes)),files_path);
    galaxy::platform::start_native_dvd(fs);DVDInit();std::size_t mounts=0,resources=0,max_source=0,max_metadata=0,max_cache=0,max_heap=0;
    const auto before=heap->getTotalFreeSize();
    for(u32 i=1;i<fs.table().size();++i){
        const auto& entry=fs.table().entry(i);if(entry.directory)continue;
        const auto path=fs.table().path(i);std::ifstream file(std::string(files_path)+path,std::ios::binary);require(bool(file),"corpus original file");
        Buffer original(entry.length);require(bool(file.read(reinterpret_cast<char*>(original.data()),original.size())),"corpus original bytes");
        galaxy::assets::Bytes source(std::move(original));
        if(galaxy::assets::is_yaz0(source))source=galaxy::assets::decompress_yaz0(source,galaxy::compat::native_archive_byte_limit);
        if(source.size()<4||source.be32(0)!=RARC_MAGIC)continue;
        galaxy::assets::RarcArchive expected(source);
        auto* archive=JKRArchive::mount(i,JKRArchive::MOUNT_MODE_MEM,heap,JKRArchive::MOUNT_DIRECTION_1);require(archive,"corpus memory mount");
        for(std::size_t n=0;n<expected.entries().size();++n){
            if(expected.entries()[n].is_directory())continue;
            const auto span=expected.file(n);void* actual=archive->getIdxResource(n);
            require(actual&&archive->getResSize(actual)==static_cast<s32>(span.size())&&!std::memcmp(actual,span.data(),span.size()),"corpus exact immutable member bytes");
            require(reinterpret_cast<std::uintptr_t>(actual)%32==0,"corpus cache alignment");
            require(archive->getResource(expected.entries()[n].id)==actual,"corpus sparse member ID");++resources;
        }
        const auto stats=galaxy::compat::archive_memory_stats(*static_cast<JKRMemArchive*>(archive));
        max_source=std::max(max_source,stats.source_bytes);max_metadata=std::max(max_metadata,stats.metadata_bytes);max_cache=std::max(max_cache,stats.cached_bytes);
        max_heap=std::max<std::size_t>(max_heap,before-heap->getTotalFreeSize());
        archive->unmount();require(heap->getTotalFreeSize()==before&&heap->check(),"corpus archive heap restored");++mounts;
    }
    galaxy::platform::stop_native_dvd();
    std::printf("Native archive corpus: mounts=%zu resources=%zu max_source=%zu max_metadata=%zu max_cache=%zu max_heap=%zu bytes; all exact byte/ID/alignment/heap checks passed\n",mounts,resources,max_source,max_metadata,max_cache,max_heap);
}
}
int main(int argc,char** argv) {
    alignas(64)static std::array<u8,32*1024*1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");auto* heap=JKRExpHeap::createRoot(arena.size(),false);require(heap,"heap");
    JKRFileLoader::initializeVolumeList();
    if(argc==4&&!std::strcmp(argv[1],"--corpus"))corpus(heap,argv[2],argv[3]);
    else {require(argc==1,"usage: archive test [--corpus FST FILES]");contract(heap);prepared_cache(heap);ownership(heap);disc(heap);}
    heap->destroy();std::puts("Native archive adapted Petari caller, ownership and bounded resource tests passed");
}
