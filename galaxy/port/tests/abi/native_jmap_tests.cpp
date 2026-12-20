#include "Game/Util/JMapInfo.hpp"
#include "Game/Util/JMapUtil.hpp"
#include "Game/Util/Array.hpp"
#include "assets/bcsv.hpp"
#include "assets/rarc.hpp"
#include "assets/yaz0.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRMemArchive.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
using namespace galaxy::assets;
using Buffer = std::vector<std::uint8_t>;
void require(bool value, const char* description) {
    if (!value) { std::fprintf(stderr, "JMap test failed: %s\n", description); std::abort(); }
}
void put16(Buffer& bytes, std::size_t at, std::uint16_t value) {
    bytes[at] = value >> 8; bytes[at+1] = value;
}
void put32(Buffer& bytes, std::size_t at, std::uint32_t value) {
    bytes[at] = value >> 24; bytes[at+1] = value >> 16; bytes[at+2] = value >> 8; bytes[at+3] = value;
}
Buffer fixture() {
    constexpr std::size_t start = 16+8*12;
    Buffer bytes(start+3*32+17);
    put32(bytes,0,3);put32(bytes,4,8);put32(bytes,8,start);put32(bytes,12,32);
    auto field = [&](std::size_t index, const char* name, u32 mask, u16 offset, u8 shift, u8 type) {
        const auto at=16+index*12;put32(bytes,at,BcsvTable::hash_name(name));put32(bytes,at+4,mask);
        put16(bytes,at+8,offset);bytes[at+10]=shift;bytes[at+11]=type;
    };
    field(0,"signed",0xffffffff,0,0,0);field(1,"packed",0xff00,4,8,3);
    field(2,"short",0xffff,8,0,4);field(3,"byte",0xff,10,0,5);
    field(4,"float",0xffffffff,12,0,2);field(5,"name",0xffffffff,16,0,6);
    field(6,"inline",0xffffffff,20,0,1);field(7,"flag",0x10,28,4,0);
    const u32 values[]={0x80000000u,0xffffffffu,17u}; const u32 names[]={0,6,11};
    for(std::size_t row=0;row<3;++row) {
        const auto at=start+row*32;put32(bytes,at,values[row]);put32(bytes,at+4,0xdead5600);
        put16(bytes,at+8,0xfffe);bytes[at+10]=0x80;put32(bytes,at+12,0x3fc00000);
        put32(bytes,at+16,names[row]);std::memcpy(bytes.data()+at+20,"fixed",6);put32(bytes,at+28,0x10);
    }
    std::memcpy(bytes.data()+start+96,"alpha\0beta\0gamma\0",17);return bytes;
}
struct ObservedJMapInfo : JMapInfo {
    unsigned& destroyed;
    explicit ObservedJMapInfo(unsigned& count) : destroyed(count) {}
    ObservedJMapInfo(const JMapInfo& other,unsigned& count) : JMapInfo(other),destroyed(count) {}
    ~ObservedJMapInfo() override { ++destroyed; }
};
void synthetic(JKRExpHeap* heap) {
    const auto before=heap->getTotalFreeSize();
    auto raw=fixture();const auto original=raw;
    {
        JMapInfo info;
        require(!info.dataExists()&&!info.getNumEntries()&&info.searchItemInfo("name")==-1,"empty metadata");
        require(!info.attach(reinterpret_cast<void*>(1)),"unknown pointer rejected before read");
        require(!info.attach(raw.data()),"unregistered host buffer needs explicit size");
        require(info.attach(raw.data(),raw.size()),"explicit bounded original bytes");
        require(info.getNumEntries()==3&&info.getNumFields()==8&&info.mData->mNumEntries==3,"native public count view");
        s32 signed_value=0;u32 unsigned_value=0;float float_value=0;bool flag=false;const char* string=nullptr;
        require(info.getValue(0,"signed",&signed_value)&&signed_value==INT32_MIN,"signed big-endian minimum");
        require(info.getValue(1,"signed",&signed_value)&&signed_value==-1,"signed minus one");
        require(info.getValue(0,"short",&signed_value)&&signed_value==-2,"signed short extension");
        require(info.getValue(0,"byte",&signed_value)&&signed_value==-128,"signed byte extension");
        require(info.getValue(0,"packed",&unsigned_value)&&unsigned_value==86,"masked and shifted long2");
        require(info.getValue(0,"float",&float_value)&&float_value==1.5f,"IEEE big-endian float");
        require(info.getValue(0,"flag",&flag)&&flag,"original bool uses masked word before shift");
        require(info.getValue(0,"name",&string)&&!std::strcmp(string,"alpha")&&string==reinterpret_cast<const char*>(raw.data()+208),"string offset remains borrowed original bytes");
        require(info.getValue(0,"inline",&string)&&!std::strcmp(string,"fixed"),"inline string");
        require(info.getValueType("packed")==3&&info.getValueType("absent")==7,"type lookup");
        signed_value=123;require(!info.getValue(0,"packed",&signed_value)&&signed_value==123,"unsupported signed mask preserves output");
        require(!info.getValue(0,"absent",&signed_value)&&!info.getValue(3,"signed",&signed_value)&&!info.getValueFast(-1,0,&signed_value)&&!info.getValueFast(0,99,&signed_value),"invalid key and indexes fail");
        require(!info.getValueFast(0,0,static_cast<s32*>(nullptr)),"null output fails");
        require(info.findElement("name","beta",0).mIndex==1&&info.findElementBinary("name","gamma").mIndex==2,"actual linear and binary search");
        require(MR::findJMapInfoElementNoCase(&info,"name","ALPHA",0).mIndex==0,"actual case-insensitive search");
        require(info.findElement("absent",s32(123),0)==info.end()&&info.findElementBinary("absent","x")==info.end(),"missing field cannot consume uninitialized value");
        require(MR::checkJMapDataEntries(JMapInfoIter(&info,2))&&!MR::checkJMapDataEntries(info.end()),"actual direct-count caller");
        auto other_source=raw;JMapInfo unrelated;require(unrelated.attach(other_source.data(),other_source.size())&&!(unrelated==info),"same-content table from another stage stays distinct");
        JMapInfo copy=info;JMapInfo separate;require(separate.attach(raw.data(),raw.size()),"second attachment");
        require(copy==info&&separate==info&&JMapInfoIter(&copy,1)==JMapInfoIter(&separate,1),"equality tracks original source identity");
        MR::AssignableArray<JMapInfo> array(2);array[0]=info;array[1]=copy;
        info=JMapInfo();require(array[0].getValue(2,"signed",&signed_value)&&signed_value==17,"actual game array assignment retains metadata");
        require(!copy.attach(nullptr,raw.size())&&!copy.attach(raw.data(),15)&&copy.getNumEntries()==3,"failed replacement preserves previous attachment");
        Buffer unaligned(raw.size()+1);std::copy(raw.begin(),raw.end(),unaligned.begin()+1);
        JMapInfo shifted;require(shifted.attach(unaligned.data()+1,raw.size())&&shifted.getValue(0,"float",&float_value)&&float_value==1.5f,"unaligned original storage");
    }
    require(raw==original&&heap->getTotalFreeSize()==before,"input and heap restored after copied metadata dies");
    void* allocated=JKRHeap::alloc(raw.size(),32,heap);std::memcpy(allocated,raw.data(),raw.size());
    {
        auto* temporary=JKRExpHeap::create(32*1024,heap,false);require(temporary,"temporary heap");
        JMapInfo from_allocation;
        { galaxy::compat::HeapAllocationScope allocations(temporary);require(from_allocation.attach(allocated),"legacy exact live allocation"); }
        JMapInfo copied=from_allocation;
        require(!JKRHeap::findFromRoot(const_cast<JMapData*>(copied.mData)),"metadata uses host storage independently of current/source heaps");
        temporary->destroy();
        s32 value=0;require(copied.getValue(2,"signed",&value)&&value==17,"metadata follows source heap beyond temporary current heap");
        require(!from_allocation.attach(static_cast<u8*>(allocated)+16),"interior allocation rejected");
    }
    JKRHeap::free(allocated,heap);require(heap->check()&&heap->getTotalFreeSize()==before,"legacy allocation and metadata released");
    {
        auto* source=JKRExpHeap::create(16384,heap,false);require(source,"sealed JMap resource heap");
        void* canonical=source->alloc(raw.size(),16);require(canonical,"JMap source bytes");std::memcpy(canonical,raw.data(),raw.size());
        require(source->adjustSize()>0,"JMap resource heap trimmed");
        while(source->getMaxAllocatableSize(16)>=16)
            require(source->alloc(source->getMaxAllocatableSize(16),16),"exhaust JMap source heap");
        const auto remaining=source->getFreeSize();
        auto* consumer=JKRExpHeap::create(16384,heap,false);require(consumer,"JMap consumer heap");
        const auto free=consumer->getTotalFreeSize();
        for(unsigned repeat=0;repeat<3;++repeat){
            unsigned destroyed=0;JMapInfo survivor;
            {
                galaxy::compat::HeapAllocationScope allocation(consumer);
                auto* first=new ObservedJMapInfo(destroyed);require(first->attach(canonical,raw.size()),"attach from sealed source heap");
                auto* copied=new ObservedJMapInfo(*first,destroyed);auto* assigned=new ObservedJMapInfo(destroyed);
                static_cast<JMapInfo&>(*assigned)=*copied;
                s32 value=0;require(assigned->getValue(2,"signed",&value)&&value==17,"copied table reads original source");
                survivor=*assigned;
            }
            consumer->freeAll();
            require(destroyed==3&&consumer->getTotalFreeSize()==free,"scene clear destroys all copied/assigned table wrappers");
            s32 value=0;require(survivor.getValue(2,"signed",&value)&&value==17,"independent copy keeps shared metadata after consumer heap clearing");
        }
        require(source->getFreeSize()==remaining&&!std::memcmp(canonical,raw.data(),raw.size()),"sealed table resource stays unchanged");
        consumer->destroy();source->destroy();require(heap->getTotalFreeSize()==before,"repeated table disposal restores game heap");
    }
    auto owned=[] { BcsvTable table{Bytes(fixture())};return table.row_bytes(2); }();
    require(owned.be32(0)==17,"owning BcsvTable slices survive owner destruction");
}
Buffer read(const std::string& path) {
    std::ifstream stream(path,std::ios::binary);require(bool(stream),"open corpus file");
    return Buffer(std::istreambuf_iterator<char>(stream),{});
}
std::size_t rows=0,tables=0,cells=0;
void check_table(ByteView bytes, bool archive_resource=false) {
    BcsvView expected(bytes);JMapInfo actual;require(archive_resource ? actual.attach(bytes.data()) : actual.attach(bytes.data(),bytes.size()),"original BCSV actual attachment");
    require(actual.getNumEntries()==static_cast<int>(expected.row_count())&&actual.getNumFields()==static_cast<int>(expected.fields().size()),"original decoded count bridge");
    for(std::size_t row=0;row<expected.row_count();++row)for(std::size_t field=0;field<expected.fields().size();++field) {
        const auto type=expected.fields()[field].type;
        if(type==BcsvType::float_value) { float value=0;require(actual.getValueFast(row,field,&value),"original float access");const float reference=expected.float_value(row,field);require(std::memcmp(&value,&reference,4)==0,"original float bridge bits"); }
        else if(type==BcsvType::inline_string||type==BcsvType::string_offset) {const char* value=nullptr;require(actual.getValueFast(row,field,&value)&&expected.string_value(row,field)==value,"original string bridge");}
        else {u32 value=0;require(actual.getValueFast(row,field,&value)&&expected.unsigned_value(row,field)==value,"original integer bridge");}
        ++cells;
    }
    rows+=expected.row_count();++tables;
}
bool table_shape(const ByteView& bytes) {
    if(bytes.size()<16)return false;
    const std::uint64_t rows=bytes.be32(0),fields=bytes.be32(4),start=bytes.be32(8),size=bytes.be32(12);
    if(rows>=1000000||!fields||fields>=2048||start<16+fields*12||start>bytes.size()||!size||rows*size>bytes.size()-start)return false;
    for(std::size_t field=0;field<fields;++field) {
        const auto at=16+field*12;const auto type=bytes.u8(at+11);const auto offset=bytes.be16(at+8);
        const auto width=(type==1||type==5)?1:type==4?2:4;
        if(type>6||bytes.u8(at+10)>=32||offset>size||width>size-offset)return false;
    }
    return true;
}
void visit(Bytes bytes,unsigned depth=0) {
    require(depth<=8,"archive recursion bound");
    if(is_yaz0(bytes))bytes=decompress_yaz0(bytes,32*1024*1024);
    if(bytes.size()>=4&&bytes.be32(0)==0x52415243) {
        RarcArchive archive(bytes);
        JKRMemArchive native;
        require(native.mountFixed(const_cast<u8*>(bytes.data()), bytes.size(), JKR_MEM_BREAK_FLAG_0),"original native archive mount");
        for(std::size_t i=0;i<archive.entries().size();++i) {
            if(archive.entries()[i].is_directory())continue;
            auto file=archive.file(i);
            if(table_shape(ByteView(file))) {
                auto* resource=native.getIdxResource(i);
                require(resource&&native.getResSize(resource)==static_cast<s32>(file.size()),"original native table resource");
                check_table(ByteView(resource,file.size()),true);
            } else visit(std::move(file),depth+1);
        }
    } else if(table_shape(ByteView(bytes)))check_table(ByteView(bytes));
}
void corpus(const std::string& path,unsigned depth=0) {
    require(depth<=16,"filesystem recursion bound");
    struct stat info{};require(lstat(path.c_str(),&info)==0,"corpus path stat");
    if(S_ISDIR(info.st_mode)) {
        DIR* directory=opendir(path.c_str());require(directory,"open corpus directory");
        while(const auto* entry=readdir(directory)) {
            if(!std::strcmp(entry->d_name,".")||!std::strcmp(entry->d_name,".."))continue;
            corpus(path+"/"+entry->d_name,depth+1);
        }
        closedir(directory);
    } else if(S_ISREG(info.st_mode)) {
        const auto dot=path.rfind('.');if(dot==std::string::npos)return;
        const auto extension=path.substr(dot);
        if(extension!=".arc"&&extension!=".szs"&&extension!=".bcsv"&&extension!=".tbl"&&extension!=".bcam")return;
        require(info.st_size<=32*1024*1024,"corpus file size bound");visit(Bytes(read(path)));
    }
}
}
int main(int argc,char** argv) {
    void* storage=nullptr;require(posix_memalign(&storage,64,16*1024*1024)==0,"arena allocation");
    require(galaxy::compat::configure_heap_arena(storage,16*1024*1024),"arena configuration");
    auto* heap=JKRExpHeap::createRoot(1,false);require(heap,"native root heap");
    JKRFileLoader::initializeVolumeList();
    synthetic(heap);
    for(int i=1;i<argc;++i)corpus(argv[i]);
    require(heap->check(),"final heap integrity");OSDestroyMutex(&JKRFileLoader::sVolumeListMutex);heap->destroy();std::free(storage);
    std::printf("Native JMap: synthetic contract passed; original tables=%zu rows=%zu cells=%zu\n",tables,rows,cells);
}
