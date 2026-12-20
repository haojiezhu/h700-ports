#include "platform/native_dvd.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRDvdFile.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

// No error UI is linked into this CPU fixture; a real JKR panic fails the test.
void JUTException::panic_f(const char*, int, const char*, ...) { std::abort(); }
namespace {
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "DVD test failed: %s\n", reason); std::abort(); }
}
template<class Predicate> void until(Predicate predicate, const char* reason) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) { require(std::chrono::steady_clock::now() < deadline, reason); std::this_thread::yield(); }
}
void put(std::vector<std::uint8_t>& data, unsigned at, u32 value) {
    for (unsigned i=0; i<4; ++i) data.at(at+i) = value >> (24-8*i);
}
struct Fixture {
    std::string path;
    std::vector<std::uint8_t> fst;
    Fixture() : fst(48+25) {
        char tmp[]="/tmp/galaxy-dvd-XXXXXX";
        auto* p=mkdtemp(tmp); require(p,"fixture directory");path=p;
        require(!mkdir((path+"/Dir").c_str(),0700),"fixture subdirectory");
        std::ofstream(path+"/Dir/data.bin",std::ios::binary) << "0123456789abcdef";
        std::ofstream(path+"/empty.bin",std::ios::binary);
        constexpr char names[]="\0Dir\0data.bin\0empty.bin\0";
        std::memcpy(fst.data()+48,names,sizeof(names));
        put(fst,0,0x01000000);put(fst,8,4);
        put(fst,12,0x01000001);put(fst,20,3);
        put(fst,24,5);put(fst,28,0xf0000000);put(fst,32,16);
        put(fst,36,14);put(fst,40,0x100);put(fst,44,0);
    }
    ~Fixture() { unlink((path+"/Dir/data.bin").c_str());unlink((path+"/empty.bin").c_str());rmdir((path+"/Dir").c_str());rmdir(path.c_str()); }
};
struct Event {
    DVDFileInfo info{};
    alignas(32) std::array<char,64> bytes{};
    std::atomic<unsigned> calls{0};
    s32 result=0;
    OSThread* thread=nullptr;
    Event() { info.cb.userData=this;require(DVDOpen("/Dir/data.bin",&info),"event opens"); }
    static void complete(s32 result, DVDFileInfo* info) {
        auto& self=*static_cast<Event*>(info->cb.userData);
        self.result=result;self.thread=OSGetCurrentThread();++self.calls;
    }
    void wait() { until([&]{return calls.load()!=0;},"completion arrives"); }
};
void metadata_and_sync() {
    require(DVDConvertPathToEntrynum("/dir/DATA.BIN")==2,"original entry number");
    require(DVDConvertPathToEntrynum("/missing")==-1,"missing entry");
    DVDDir directory{};DVDDirEntry entry{};
    require(DVDOpenDir("/",&directory),"root directory");
    require(DVDReadDir(&directory,&entry)&&entry.entryNum==1&&entry.isDir&&!std::strcmp(entry.name,"Dir"),"root directory entry");
    require(DVDReadDir(&directory,&entry)&&entry.entryNum==3&&!entry.isDir,"subtree skipped");
    require(!DVDReadDir(&directory,&entry)&&DVDCloseDir(&directory),"directory end");
    char cwd[2]{};require(DVDGetCurrentDir(cwd,2)&&!std::strcmp(cwd,"/"),"root cwd");
    require(!DVDGetCurrentDir(cwd,1)&&cwd[0]==0,"bounded cwd");
    Event e;
    require(e.info.startAddr==0xf0000000&&e.info.cb.userData==&e,"word offset and caller userData preserved");
    e.bytes.fill('x');
    require(DVDReadPrio(&e.info,e.bytes.data()+1,32,0,2)==32,"synchronous aligned read");
    require(e.bytes[0]=='x'&&e.bytes[33]=='x'&&!std::memcmp(e.bytes.data()+1,"0123456789abcdef",16),"read canaries and content");
    for(unsigned i=17;i<33;++i)require(e.bytes[i]==0,"aligned zero padding");
    require(DVDReadPrio(&e.info,e.bytes.data(),4,4,2)==4&&!std::memcmp(e.bytes.data(),"4567",4),"exact file byte offset");
    require(DVDReadPrio(&e.info,e.bytes.data(),4,3,2)==-1,"word-unaligned offset rejected");
    require(DVDReadPrio(&e.info,e.bytes.data(),-1,0,2)==-1,"negative size rejected");
    require(DVDReadPrio(&e.info,e.bytes.data(),32,16,2)==-1,"past padding rejected");
    require(DVDReadPrio(&e.info,e.bytes.data(),0,17,2)==-1,"past EOF offset rejected");
    require(DVDClose(&e.info)&&!DVDReadAsyncPrio(&e.info,e.bytes.data(),16,0,nullptr,2),"closed handle rejects reads");
}
void queued_cancellation() {
    DVDPause();
    Event e;
    require(DVDReadAsyncPrio(&e.info,e.bytes.data(),16,0,Event::complete,2),"queued read");
    require(!DVDReadAsyncPrio(&e.info,e.bytes.data(),16,0,Event::complete,2),"active command resubmission rejected");
    require(DVDGetCommandBlockStatus(&e.info.cb)==DVD_STATE_WAITING,"queued state");
    require(!DVDCancel(&e.info.cb),"queued cancel succeeds");
    require(e.calls==1&&e.result==-3&&DVDGetCommandBlockStatus(&e.info.cb)==DVD_STATE_CANCELED,"cancel callback exactly once");
    require(e.bytes[0]==0,"queued cancellation performs no read");
    Event closed;
    require(DVDReadAsyncPrio(&closed.info,closed.bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
        auto& e=*static_cast<Event*>(file->cb.userData);
        require(result==-3&&!DVDReadAsyncPrio(file,e.bytes.data(),16,0,Event::complete,2),"cancel callback cannot restart a closing command");
        ++e.calls;
    },2),"close cancellation request");
    require(DVDClose(&closed.info)&&closed.calls==1,"close drains cancellation callback");
    auto* freed=new Event;
    require(DVDReadAsyncPrio(&freed->info,freed->bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
        require(result==-3,"close cancellation result before freeing owner");delete static_cast<Event*>(file->cb.userData);
    },2),"self-freeing cancellation callback submitted");
    require(DVDClose(&freed->info),"close does not access handle after cancellation callback frees it");
    require(DVDReadAsyncPrio(&e.info,e.bytes.data(),16,0,Event::complete,2),"reuse canceled command");
    DVDResume();until([&]{return e.calls==2;},"reused command completes");
    require(e.result==16&&e.thread!=OSGetCurrentThread(),"normal callback comes from service thread");
    require(DVDClose(&e.info),"close reused handle");
}
std::array<unsigned,128> order;
unsigned order_count;
void ordered(s32 result, DVDFileInfo* file) {
    require(result==0,"zero-length queued read");
    order[order_count++]=static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(file->cb.userData));
}
void bounded_priority_queue() {
    DVDPause();order_count=0;
    std::array<DVDFileInfo,129> files{};
    for(unsigned i=0;i<files.size();++i){require(DVDOpen("empty.bin",&files[i]),"empty file open");files[i].cb.userData=reinterpret_cast<void*>(static_cast<std::uintptr_t>(i));}
    for(unsigned i=0;i<128;++i)require(DVDReadAsyncPrio(&files[i],nullptr,0,0,ordered,i%4),"queue capacity accepted");
    require(!DVDReadAsyncPrio(&files[128],nullptr,0,0,ordered,0),"queue saturation returned to producer");
    DVDResume();
    until([&]{const auto token=OSDisableInterrupts();const bool done=order_count==128;OSRestoreInterrupts(token);return done;},"priority queue drains");
    for(unsigned p=0;p<4;++p)for(unsigned n=0;n<32;++n)require(order[p*32+n]==p+4*n,"priority followed by FIFO");
    for(auto& file:files)require(DVDClose(&file),"close queue handles");
}
struct Repeating : Event {
    static void complete(s32 result, DVDFileInfo* file) {
        auto& self=*static_cast<Repeating*>(file->cb.userData);
        require(result==16&&!std::memcmp(self.bytes.data(),"0123456789abcdef",16),"repeated read data");
        const auto count=++self.calls;
        if(count<500)require(DVDReadAsyncPrio(file,self.bytes.data(),16,0,complete,1),"callback resubmission");
    }
};
void callback_lifetimes() {
    Repeating repeat;repeat.info.cb.userData=&repeat;
    require(DVDReadAsyncPrio(&repeat.info,repeat.bytes.data(),16,0,Repeating::complete,1),"start callback chain");
    until([&]{return repeat.calls==500;},"500 generations finish");require(DVDClose(&repeat.info),"close repeated handle");
    struct Owned : Event { std::atomic<bool>* done; };
    std::atomic<bool> destroyed{false};auto* object=new Owned;object->done=&destroyed;object->info.cb.userData=object;
    require(DVDReadAsyncPrio(&object->info,object->bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
        auto* object=static_cast<Owned*>(file->cb.userData);auto* done=object->done;
        require(result==16&&DVDClose(file),"callback closes own handle");delete object;done->store(true);
    },2),"self-freeing callback submitted");
    until([&]{return destroyed.load();},"callback freed owner");
    // Crossing the service gate also waits for its callback epilogue.
    (void)DVDGetDriveStatus();
}
void cancellation_waits_for_callback() {
    struct Blocked : Event { std::atomic<bool> entered{false}; OSMessageQueue queue{}; OSMessage slot{}; } e;
    OSInitMessageQueue(&e.queue,&e.slot,1);
    e.info.cb.userData=&e;
    require(DVDReadAsyncPrio(&e.info,e.bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
        auto& e=*static_cast<Blocked*>(file->cb.userData);require(result==16,"blocked callback data");e.entered=true;
        OSReceiveMessage(&e.queue,nullptr,OS_MESSAGE_BLOCK);e.calls++;
    },2),"blocked callback submission");
    until([&]{return e.entered.load();},"callback entered");
    std::atomic<bool> started{false},returned{false};
    std::atomic<OSThread*> cancel_thread{nullptr};
    std::thread cancel([&]{cancel_thread=OSGetCurrentThread();started=true;require(!DVDCancel(&e.info.cb),"concurrent cancel");returned=true;});
    until([&]{return started.load();},"canceller started");
    until([&]{
        const auto gate=OSDisableInterrupts();
        const bool ready=returned||cancel_thread.load()->queue;
        OSRestoreInterrupts(gate);return ready;
    },"cancellation reaches native wait");
    require(!returned,"cancel cannot return through active callback");
    require(OSSendMessage(&e.queue,nullptr,OS_MESSAGE_NOBLOCK),"release callback waiting outside service gate");cancel.join();require(e.calls==1&&returned,"callback quiesces before cancellation returns");DVDClose(&e.info);
}
void cancel_resubmitted_generation() {
    struct State { std::atomic<bool> entered{false},first_done{false},deleted{false},cancel_started{false},closed{false}; } state;
    struct Owner : Event { State* state; OSMessageQueue queue{}; OSMessage slot{}; unsigned cookie=0x1234; };
    auto* owner=new Owner;owner->state=&state;owner->info.cb.userData=owner;
    OSInitMessageQueue(&owner->queue,&owner->slot,1);
    require(DVDReadAsyncPrio(&owner->info,owner->bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
        auto* owner=static_cast<Owner*>(file->cb.userData);
        require(result==16,"first generation completed");
        require(DVDReadAsyncPrio(file,owner->bytes.data(),16,0,[](s32 result,DVDFileInfo* file){
            auto* owner=static_cast<Owner*>(file->cb.userData);auto* state=owner->state;
            require((result==-3||result==16)&&state->first_done,"second completion waits for previous callback");
            delete owner;state->deleted=true;
        },2),"first callback resubmits second generation");
        owner->state->entered=true;
        OSReceiveMessage(&owner->queue,nullptr,OS_MESSAGE_BLOCK);
        require(owner->cookie==0x1234,"owner remains alive until previous callback finishes");
        owner->state->first_done=true;
    },2),"generation lifetime test submission");
    until([&]{return state.entered.load();},"first callback blocks after resubmission");
    std::atomic<OSThread*> close_thread{nullptr};
    std::thread close([&]{close_thread=OSGetCurrentThread();state.cancel_started=true;require(DVDClose(&owner->info),"close resubmitted generations");state.closed=true;});
    until([&]{return state.cancel_started.load();},"generation closer starts");
    until([&]{
        const auto gate=OSDisableInterrupts();
        const bool ready=state.closed||close_thread.load()->queue;
        OSRestoreInterrupts(gate);return ready;
    },"generation close reaches native wait");
    require(!state.deleted&&!state.closed,"close cannot complete later callback before earlier callback");
    require(OSSendMessage(&owner->queue,nullptr,OS_MESSAGE_NOBLOCK),"release first generation");
    close.join();require(state.first_done&&state.deleted&&state.closed,"all callback generations quiesce");
}
void actual_jkr(JKRExpHeap* root) {
    const auto before=root->getTotalFreeSize();
    std::vector<std::thread> readers;
    for(unsigned t=0;t<4;++t)readers.emplace_back([&]{
        galaxy::compat::HeapAllocationScope scope(root);
        for(unsigned i=0;i<100;++i){
            auto* file=new JKRDvdFile(2);alignas(32)std::array<char,32> data{};
            require(file->isAvailable()&&file->getFileID()==0xf0000000,"real JKR open and identity");
            require(file->readData(data.data(),32,0)==32&&!std::memcmp(data.data(),"0123456789abcdef",16),"real JKR callback/sync");
            delete file;
        }
    });
    for(auto& reader:readers)reader.join();
    require(JKRDvdFile::sDvdList.getNumLinks()==0,"real JKR list quiescent");
    require(root->getTotalFreeSize()==before&&root->check(),"real JKR lifetime restores game heap");
}
void corpus(const char* fst_path, const char* files_path) {
    std::ifstream input(fst_path,std::ios::binary|std::ios::ate);
    require(bool(input),"open original FST");const auto size=input.tellg();
    require(size>0&&size<=8*1024*1024,"original FST byte bound");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));input.seekg(0);
    require(bool(input.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"read original FST");
    galaxy::platform::DiscFilesystem fs(galaxy::assets::Bytes(std::move(bytes)),files_path);
    galaxy::platform::start_native_dvd(fs);DVDInit();
    unsigned count=0;std::uint64_t total=0;
    for(u32 i=1;i<fs.table().size();++i){
        const auto& entry=fs.table().entry(i);if(entry.directory)continue;
        DVDFileInfo file{};require(DVDFastOpen(i,&file),"original fast open");
        const auto name=fs.table().path(i);require(DVDConvertPathToEntrynum(name.c_str())==static_cast<s32>(i),"original lookup identity");
        std::ifstream original(std::string(files_path)+name,std::ios::binary);require(bool(original),"original reference stream");
        for(u32 offset:{0u,entry.length>32?(entry.length-32)&~3u:0u}){
            const auto length=std::min<u32>(32,entry.length-offset);
            std::array<char,32> actual{},expected{};
            require(DVDReadPrio(&file,actual.data(),length,offset,2)==static_cast<s32>(length),"original DVD edge read");
            original.seekg(offset);require(bool(original.read(expected.data(),length)),"original reference edge read");
            require(actual==expected,"original DVD bytes equal raw extracted file");
        }
        require(DVDClose(&file),"original file close");total+=entry.length;++count;
    }
    galaxy::platform::stop_native_dvd();
    std::printf("Native DVD original corpus: files=%u file_bytes=%llu lookup/sync/edge-byte comparisons passed\n",count,static_cast<unsigned long long>(total));
}
}
int main(int argc,char** argv) {
    if(argc==4&&!std::strcmp(argv[1],"--corpus")){corpus(argv[2],argv[3]);return 0;}
    require(argc==1,"usage: petari_native_dvd_test [--corpus FST FILES]");
    Fixture fixture;
    galaxy::platform::DiscFilesystem filesystem(galaxy::assets::Bytes(fixture.fst),fixture.path.c_str());
    alignas(64)static std::array<unsigned char,4*1024*1024> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"game arena");
    auto* root=JKRExpHeap::createRoot(arena.size(),false);require(root,"game heap");
    galaxy::platform::start_native_dvd(filesystem);DVDInit();
    metadata_and_sync();queued_cancellation();bounded_priority_queue();callback_lifetimes();cancellation_waits_for_callback();cancel_resubmitted_generation();actual_jkr(root);
    DVDCommandBlock probe{};std::atomic<int> checked{-1};probe.userData=&checked;
    require(DVDCheckDiskAsync(&probe,[](s32 result,DVDCommandBlock* p){static_cast<std::atomic<int>*>(p->userData)->store(result);}),"check mounted disc");
    until([&]{return checked.load()!=-1;},"disc check callback");require(checked==TRUE,"mounted disc available");
    (void)DVDGetDriveStatus();
    Event failed;
    require(!unlink((fixture.path+"/Dir/data.bin").c_str()),"remove owned fixture to simulate missing disc data");
    require(DVDReadPrio(&failed.info,failed.bytes.data(),16,0,2)==-1,"I/O error reaches synchronous reader");
    require(DVDGetDriveStatus()==DVD_STATE_FATAL_ERROR&&DVDGetCommandBlockStatus(&failed.info.cb)==DVD_STATE_FATAL_ERROR,"I/O error sets actual failure state");
    checked=-1;
    require(DVDCheckDiskAsync(&probe,[](s32 result,DVDCommandBlock* p){static_cast<std::atomic<int>*>(p->userData)->store(result);}),"check failed disc");
    until([&]{return checked.load()!=-1;},"failed disc check callback");require(checked==FALSE,"failed media does not report healthy");
    DVDClose(&failed.info);(void)DVDGetDriveStatus();galaxy::platform::stop_native_dvd();
    require(root->check(),"final heap integrity");root->destroy();
    std::puts("Native DVD priority, cancellation, callback lifetime and actual JKR tests passed");
}
