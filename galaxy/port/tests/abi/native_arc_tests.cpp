#include "assets/u8.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <nw4r/lyt/arcResourceAccessor.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

extern "C" int native_arc_c_contract(void);
void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
namespace {
using Buffer = std::vector<u8>;
using galaxy::assets::ByteView;
using galaxy::assets::U8View;
void require(bool condition,const char* reason) { if(!condition){std::fprintf(stderr,"ARC test failed: %s\n",reason);std::abort();} }
void put(Buffer& bytes,std::size_t at,u32 value){for(unsigned i=0;i<4;++i)bytes.at(at+i)=value>>(24-8*i);}
Buffer fixture() {
    const std::vector<std::string> names={"","arc","font","test.brfnt","empty","layout","test.brlyt","outside.bin","."};
    Buffer strings;std::vector<u32> offsets;
    for(const auto& name:names){offsets.push_back(strings.size());strings.insert(strings.end(),name.begin(),name.end());strings.push_back(0);}
    const u32 fst=32,strings_at=fst+names.size()*12,metadata_end=strings_at+strings.size(),payload=(metadata_end+31)&~31u;
    Buffer bytes(payload+32);
    put(bytes,0,0x55aa382d);put(bytes,4,fst);put(bytes,8,metadata_end-fst);put(bytes,12,payload);
    const auto entry=[&](unsigned i,bool directory,u32 offset,u32 length){put(bytes,fst+12*i,(u32(directory)<<24)|offsets[i]);put(bytes,fst+12*i+4,offset);put(bytes,fst+12*i+8,length);};
    entry(0,true,0,9);entry(1,true,0,7);entry(2,true,1,5);entry(3,false,payload,4);entry(4,false,payload+4,0);
    entry(5,true,1,7);entry(6,false,payload+8,5);entry(7,false,payload+16,3);entry(8,false,payload+20,1);
    std::memcpy(bytes.data()+strings_at,strings.data(),strings.size());std::memcpy(bytes.data()+payload,"FONT",4);
    std::memcpy(bytes.data()+payload+8,"LAYT!",5);std::memcpy(bytes.data()+payload+16,"OUT",3);bytes[payload+20]='.';
    return bytes;
}
void api_contract(JKRExpHeap* heap) {
    const auto free=heap->getTotalFreeSize();const auto original=fixture();Buffer bytes(original.size()+1);std::copy(original.begin(),original.end(),bytes.begin()+1);
    ARCHandle handle{};require(!ARCInitHandle(reinterpret_cast<void*>(1),&handle)&&!handle.archiveStartAddr,"unbounded pointer rejected before header access");
    require(ARCInitHandleBounded(bytes.data()+1,original.size(),&handle),"unaligned bounded U8 source");
    require(handle.entryNum==9&&handle.currDir==0,"decoded native handle");
    require(ARCConvertPathToEntrynum(&handle,"")==0&&ARCConvertPathToEntrynum(&handle,"/ARC/FONT/TEST.BRFNT")==3,"empty root and folded absolute lookup");
    require(ARCConvertPathToEntrynum(&handle,"../arc/./font/../layout/test.brlyt")==6,"dot/parent semantics and root clamp");
    require(ARCConvertPathToEntrynum(&handle,"arc//outside.bin")==7,"SDK repeated slash resets root");
    require(ARCConvertPathToEntrynum(&handle,"arc/font/test.brfnt/")==-1&&ARCConvertPathToEntrynum(&handle,"missing")==-1,"file traversal and missing path");
    require(ARCChangeDir(&handle,"/arc/font"),"current directory set");
    std::array<char,32> path{};require(ARCGetCurrentDir(&handle,path.data(),path.size())&&!std::strcmp(path.data(),"/arc/font/"),"current directory includes trailing slash");
    char short_path[3]={'x','x','z'};require(!ARCGetCurrentDir(&handle,short_path,2)&&short_path[1]==0&&short_path[2]=='z',"bounded current directory output");
    require(!ARCGetCurrentDir(&handle,short_path,0)&&!ARCChangeDir(&handle,"test.brfnt")&&handle.currDir==2,"zero path output and failed change preserve cwd");
    ARCFileInfo file{};require(ARCOpen(&handle,"test.brfnt",&file)&&ARCGetLength(&file)==4,"actual open and member length");
    auto* member=ARCGetStartAddrInMem(&file);require(member==bytes.data()+1+handle.fileOffset&&!std::memcmp(member,"FONT",4),"borrowed exact original member view");
    require(!galaxy::compat::resolve_native_resource_size(member),"interior U8 view is not an unsized known allocation");
    require(ARCClose(&file)&&!ARCGetStartAddrInMem(&file)&&!ARCClose(&file),"file close invalidates handle");
    require(!ARCFastOpen(&handle,-1,&file)&&!ARCFastOpen(&handle,9,&file)&&!ARCFastOpen(&handle,2,&file),"invalid indexes and directory open rejected");
    require(ARCFastOpen(&handle,4,&file)&&ARCGetStartAddrInMem(&file)&&!ARCGetLength(&file),"empty file extent");ARCClose(&file);
    ARCDir directory{};ARCDirEntry entry{};require(ARCOpenDir(&handle,"/",&directory),"root directory iteration");
    require(ARCReadDir(&directory,&entry)&&entry.entryNum==1&&entry.isDir,"direct root directory");
    require(ARCReadDir(&directory,&entry)&&entry.entryNum==7&&!entry.isDir,"directory subtree skipped");
    require(!ARCReadDir(&directory,&entry)&&!entry.handle,"dot entry skipped and end output cleared");
    require(ARCCloseDir(&directory)&&!ARCReadDir(&directory,&entry)&&!ARCCloseDir(&directory),"closed directory fails safely");
    require(!ARCOpenDir(&handle,"/outside.bin",&directory)&&!directory.handle,"file is not directory");
    require(std::equal(original.begin(),original.end(),bytes.begin()+1),"SDK never mutates source");
    require(!ARCInitHandleBounded(bytes.data()+1,31,&handle)&&!handle.nativeTag&&ARCConvertPathToEntrynum(&handle,"/")==-1,"failed reinitialization clears validity");
    void* allocation=JKRHeap::alloc(original.size(),32,heap);std::memcpy(allocation,original.data(),original.size());
    require(ARCInitHandle(allocation,&handle),"legacy exact game allocation mount");
    require(ARCFastOpen(&handle,3,&file)&&!galaxy::compat::resolve_native_resource_size(ARCGetStartAddrInMem(&file)),"game allocation U8 member still needs explicit returned extent");ARCClose(&file);
    require(!ARCInitHandle(static_cast<u8*>(allocation)+32,&handle),"legacy interior allocation rejected");JKRHeap::free(allocation,heap);
    require(heap->getTotalFreeSize()==free&&heap->check(),"allocation-free SDK handle lifetime");
}
void accessor_contract(JKRExpHeap* heap) {
    const auto free=heap->getTotalFreeSize();auto bytes=fixture();const auto before=bytes;
    {
        nw4r::lyt::ArcResourceAccessor accessor;u32 size=123;
        require(!accessor.GetResource(0,"test.brfnt",&size)&&!size,"empty actual accessor fails with zero length");
        require(accessor.Attach(bytes.data(),bytes.size(),"arc"),"actual bounded accessor attachment");
        require(!accessor.GetFont("unknown"),"actual empty font-reference list");
        void* font=accessor.GetResource(0x666f6e74,"TEST.BRFNT",&size);
        require(font&&size==4&&!std::memcmp(font,"FONT",4)&&accessor.mArcHandle.currDir==0,"typed accessor member and restored cwd");
        require(accessor.GetResource(0,"test.brlyt",&size)&&size==5&&accessor.mArcHandle.currDir==0,"recursive name lookup and restored cwd");
        require(!accessor.GetResource(0x6e6f7065,"test.brfnt",&size)&&!size&&accessor.mArcHandle.currDir==0,"type miss leaves cwd and size clean");
        require(!accessor.GetResource(0,"missing",&size)&&!size&&accessor.mArcHandle.currDir==0,"recursive miss restores cwd");
        require(accessor.Attach(bytes.data(),bytes.size(),"./")&&accessor.GetResource(0,"outside.bin",&size)&&size==3,"IsbnManager-style root attach and recursive resource");
        require(!accessor.Attach(bytes.data(),bytes.size(),"not-a-root")&&!accessor.mArcBuf&&!accessor.GetResource(0,"test.brfnt",&size)&&!size,"failed repeated attach drops old validity");
        require(!accessor.Attach(bytes.data(),bytes.size(),std::string(128,'x').c_str()),"overlong root rejected without truncation");
        require(!accessor.Attach(bytes.data(),"arc"),"host borrowed data requires explicit size");
    }
    require(bytes==before&&heap->getTotalFreeSize()==free,"actual accessor borrows without writes or heap allocations");
}
Buffer nested(unsigned count) {
    const u32 fst = 32, strings = fst + count * 12, data = (strings + 3 + 31) & ~31u;
    Buffer bytes(data); put(bytes, 0, 0x55aa382d); put(bytes, 4, fst); put(bytes, 8, count * 12 + 3); put(bytes, 12, data);
    bytes[strings + 1] = 'a';
    for (unsigned i = 0; i < count; ++i) {
        put(bytes, fst + i * 12, 0x01000000 | (i ? 1 : 0));
        put(bytes, fst + i * 12 + 4, i ? i - 1 : 0); put(bytes, fst + i * 12 + 8, count);
    }
    return bytes;
}
void malformed() {
    const auto bytes=fixture();
    const auto rejects=[&](Buffer bad){ARCHandle handle{};require(!ARCInitHandleBounded(bad.data(),bad.size(),&handle)&&!handle.nativeTag,"malformed U8 rejected with clear state");};
    for(u32 length:{0u,3u,31u,43u,static_cast<u32>(bytes.size()-16)}){ARCHandle handle{};require(!ARCInitHandleBounded(const_cast<u8*>(bytes.data()),length,&handle),"truncated U8");}
    ARCHandle boundary{};
    auto deepest = nested(64); require(ARCInitHandleBounded(deepest.data(),deepest.size(),&boundary), "64-level directory bound accepted");
    require(ARCChangeDir(&boundary,std::string(63*2,'/').c_str()), "finite repeated root separators");
    rejects(nested(65));
    require(!ARCInitHandleBounded(const_cast<u8*>(bytes.data()),galaxy::assets::u8_archive_byte_limit+1,&boundary), "declared source cap rejects before header read");
    auto bad=bytes;put(bad,4,0xfffffff0);rejects(bad);bad=bytes;put(bad,40,0xffffffff);rejects(bad);
    bad=bytes;put(bad,32+12,0x02000001);rejects(bad);bad=bytes;put(bad,32+12+8,1);rejects(bad);
    bad=bytes;put(bad,32+24+4,0);rejects(bad);bad=bytes;put(bad,32+36+4,0xfffffff0);rejects(bad);
    bad=bytes;put(bad,32+36,0x00ffffff);rejects(bad);bad=bytes;put(bad,12,32);rejects(bad);
    bad=bytes;put(bad,32+36+8,0xffffffff);rejects(bad);
    bad=bytes;put(bad,36,1);rejects(bad);
    bad=bytes;put(bad,40,65537);rejects(bad);
    bad=bytes;put(bad,32,0);rejects(bad);
    bad=bytes;std::fill(bad.begin()+32+9*12,bad.begin()+32+ByteView(bytes.data(),bytes.size()).be32(8),u8('x'));rejects(bad);
}
void corpus(const char* directory) {
    std::vector<std::string> paths={"HomeButton2/SpeakerSe.arc","UsEnglish/LayoutData/HomeButton.arc","UsFrench/LayoutData/HomeButton.arc","UsSpanish/LayoutData/HomeButton.arc"};
    std::size_t entries=0,files=0,total=0;
    for(const auto& path:paths){
        std::ifstream input(std::string(directory)+"/"+path,std::ios::binary|std::ios::ate);require(bool(input),"corpus input");const auto length=input.tellg();
        Buffer original(static_cast<std::size_t>(length));input.seekg(0);require(bool(input.read(reinterpret_cast<char*>(original.data()),original.size())),"corpus read");
        galaxy::assets::Bytes source(std::move(original));if(galaxy::assets::is_yaz0(source))source=galaxy::assets::decompress_yaz0(source,galaxy::assets::u8_archive_byte_limit);
        const Buffer immutable(source.data(), source.data()+source.size());
        const U8View expected{ByteView(source)};ARCHandle handle{};require(ARCInitHandleBounded(const_cast<u8*>(source.data()),source.size(),&handle),"corpus native init");
        nw4r::lyt::ArcResourceAccessor accessor;require(accessor.Attach(const_cast<u8*>(source.data()),source.size(),"/"),"corpus actual accessor");
        for(u32 i=0;i<handle.entryNum;++i){
            const auto record=expected.entry(i);++entries;
            if(record.directory){
                const auto name=expected.directory_path(i);require(ARCChangeDir(&handle,name.c_str()),"corpus directory path lookup");
                std::array<char,4097> actual{};require(ARCGetCurrentDir(&handle,actual.data(),actual.size())&&name==actual.data(),"corpus current path round trip");continue;
            }
            ARCFileInfo info{};require(ARCFastOpen(&handle,i,&info),"corpus file index");const auto bytes=expected.file(i);
            require(ARCGetLength(&info)==bytes.size()&&ARCGetStartAddrInMem(&info)==bytes.data(),"corpus exact original member pointer and extent");
            u32 size=0;const auto name=std::string(expected.name(i));const auto* resource=accessor.GetResource(0,name.c_str(),&size);
            require(resource&&size==bytes.size()&&!std::memcmp(resource,bytes.data(),bytes.size()),"corpus actual accessor bytes");
            ARCClose(&info);++files;total+=bytes.size();
        }
        require(std::equal(immutable.begin(),immutable.end(),source.data()), "corpus entire original source remains immutable");
    }
    std::printf("Native U8 corpus: archives=%zu entries=%zu files=%zu member_bytes=%zu actual ARC/accessor checks passed\n",paths.size(),entries,files,total);
}
}
int main(int argc,char** argv){
    alignas(64)static std::array<u8,2*1024*1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena");auto* heap=JKRExpHeap::createRoot(arena.size(),false);require(heap,"heap");
    JKRFileLoader::initializeVolumeList();require(native_arc_c_contract(),"C ABI entry points and default failure states");
    if(argc==3&&!std::strcmp(argv[1],"--corpus"))corpus(argv[2]);
    else{require(argc==1,"usage: arc_test [--corpus FILES]");api_contract(heap);accessor_contract(heap);malformed();}
    require(heap->check(),"final heap integrity");heap->destroy();std::puts("Native U8 and actual nw4r accessor tests passed");
}
