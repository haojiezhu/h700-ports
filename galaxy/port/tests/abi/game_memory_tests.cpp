#include "platform/native_game_memory.hpp"
#include "platform/native_aralt.hpp"
#include "compat/native_heap.hpp"
#include <Game/System/HeapMemoryWatcher.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <revolution/os.h>
#include <revolution/aralt.h>
#include <array>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace galaxy::platform;
namespace {
void require(bool value,const char* reason) {
    if (!value) { std::fprintf(stderr,"game memory: %s\n",reason); std::abort(); }
}
std::uintptr_t address(const void* pointer) { return reinterpret_cast<std::uintptr_t>(pointer); }
struct Storage {
    unsigned char* data{};
    std::size_t size;
    explicit Storage(std::size_t bytes):size(bytes) {
        void* memory=nullptr;
        require(posix_memalign(&memory,64,bytes)==0,"backing storage"); data=static_cast<unsigned char*>(memory);
        require(address(data)>UINT32_MAX,"full-width backing address fixture");
        std::memset(data,0xa5,size);
    }
    ~Storage() { std::free(data); }
};
void rejected_transfer(unsigned kind) {
    const auto child=fork(); require(child>=0,"fork failed");
    if (!child) {
        rlimit limit{0,0}; setrlimit(RLIMIT_CORE,&limit);
        unsigned char byte=0;
        if(kind==0) ARAlloc(1);
        if(kind==1) ARStartDMA(0,address(&byte),reserved_aram_bytes,1);
        if(kind==2) ARStartDMA(1,UINTPTR_MAX,address(&byte),1);
        if(kind==3) ARStartDMA(2,address(&byte),aram_prefix,1);
        if(kind==4) checked_audio_aram_offset(reinterpret_cast<void*>((std::uintptr_t{1}<<40)|aram_prefix),1);
        if(kind==5) checked_audio_aram_offset(reinterpret_cast<void*>(std::uintptr_t{reserved_aram_bytes-1}),2);
        if(kind==6) audio_aram_span(reserved_aram_bytes-1,2);
        if(kind==7) audio_aram_span(aram_prefix-1,1);
        _exit(1);
    }
    int status=0; require(waitpid(child,&status,0)==child,"wait failed");
    require(WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT,"invalid ARAM operation accepted");
}
void exercise() {
    Storage primary(32<<20), secondary(64<<20);
    require(!OSGetMEM2ArenaLo()&&!OSGetMEM2ArenaHi(),"unconfigured MEM2 pointers");
    require(!configure_game_arenas(primary.data,primary.size,primary.data+32,primary.size-32),"overlap rejected");
    require(!configure_game_arenas(primary.data,primary.size,secondary.data,reserved_aram_bytes),"missing graphics heap reservation rejected");
    require(!configure_game_arenas(primary.data,primary.size,secondary.data,std::size_t{INT32_MAX}+1),"oversized secondary rejected");
    require(configure_game_arenas(primary.data,primary.size,secondary.data,secondary.size),"valid game arenas");
    require(!configure_game_arenas(primary.data,primary.size,secondary.data,secondary.size),"duplicate registration rejected");
    require(OSGetMEM2ArenaLo()==secondary.data&&OSGetMEM2ArenaHi()==secondary.data+secondary.size,"full-width MEM2 bounds");
    const auto allowed_end=secondary.data+(48<<20);
    OSSetMEM2ArenaHi(allowed_end);
    HeapMemoryWatcher::createRootHeap();
    auto* root=JKRHeap::sRootHeap;
    auto* graphics=HeapMemoryWatcher::sRootHeapGDDR3;
    require(root&&graphics&&root!=graphics,"actual Petari bootstrap creates both roots");
    require(JKRHeap::sCurrentHeap==root&&graphics->getParent()==root,"bootstrap parent/current heap");
    require(JKRHeap::getAltAramStartAdr()==secondary.data,"ARAM backing pointer must not truncate");
    require(OSGetMEM2ArenaHi()==secondary.data+reserved_aram_bytes,"ARAM prefix plus audio payload reserved");
    require(graphics->getEnd()==allowed_end,"pre-boot arena high bound honored");
    require(graphics->getStart()>=secondary.data+reserved_aram_bytes+sizeof(JKRExpHeap),"graphics excludes ARAM and native header");
    require(!release_game_arenas()&&!galaxy::compat::reset_heap_arena_configuration(),"live root owns storage registration");
    auto* normal=static_cast<unsigned char*>(root->alloc(1<<20,32));
    auto* model=static_cast<unsigned char*>(graphics->alloc(16<<20,32));
    require(normal&&model&&JKRHeap::findFromRoot(model)==graphics,"actual original heaps allocate/route full-width pointers");
    std::memset(normal,0x33,1<<20); std::memset(model,0x66,16<<20);
    require(ARInit(nullptr,0)==aram_prefix&&ARGetSize()==reserved_aram_bytes,"ARAM init exposes prefix plus usable audio bytes");
    ARQInit();
    require(ARAlloc(audio_aram_bytes)==aram_prefix&&ARAlloc(0)==reserved_aram_bytes,"original audio allocation fits exactly");
    require(ARInit(nullptr,0)==aram_prefix&&ARAlloc(0)==reserved_aram_bytes,"repeat initialization retains allocation cursor");
    std::memset(secondary.data+aram_prefix,0x99,audio_aram_bytes);
    std::array<unsigned char,96> samples{}, output{};
    for(unsigned i=0;i<samples.size();++i) samples[i]=static_cast<unsigned char>(i*17);
    ARStartDMA(0,address(samples.data()),aram_prefix,samples.size());
    ARStartDMA(1,aram_prefix,address(output.data()),output.size());
    require(samples==output,"64-bit main-RAM addresses and ARAM offsets round trip");
    require(checked_audio_aram_offset(reinterpret_cast<void*>(std::uintptr_t{aram_prefix}),samples.size())==aram_prefix,"stream ARAM handle stays an offset");
    require(audio_aram_span(aram_prefix,samples.size())==secondary.data+aram_prefix,"DSP receives full-width backing pointer");
    require(!std::memcmp(audio_aram_span(aram_prefix,samples.size()),samples.data(),samples.size()),"DSP span sees actual DMA bytes");
    require(audio_aram_span(reserved_aram_bytes,0)==secondary.data+reserved_aram_bytes,"empty end span");
    const auto tail=reserved_aram_bytes-static_cast<u32>(samples.size());
    ARStartDMA(0,address(samples.data()),tail,samples.size());
    ARStartDMA(1,tail,address(output.data()),output.size());
    require(samples==output,"last valid ARAM transfer touches exact payload end");
    ARStartDMA(0,0,reserved_aram_bytes,0);
    for(unsigned kind=0;kind<8;++kind) rejected_transfer(kind);
    std::memset(secondary.data+aram_prefix,0x99,audio_aram_bytes);
    require(secondary.data[aram_prefix-1]==0xa5&&secondary.data[reserved_aram_bytes-1]==0x99,
        "full audio capacity leaves prefix intact");
    require(model[0]==0x66&&model[(16<<20)-1]==0x66&&normal[0]==0x33,"audio/graphics/primary spans remain disjoint");
    for (auto* p=allowed_end;p<secondary.data+secondary.size;++p) require(*p==0xa5,"out-of-arena memory unchanged");
    root->free(normal); graphics->free(model);
    require(root->check()&&graphics->check(),"heap invariants after full audio payload write");
    root->destroy();
    require(!JKRHeap::sRootHeap&&release_game_arenas(),"quiescent game arena teardown");
    require(!OSGetMEM2ArenaLo()&&!OSGetMEM2ArenaHi()&&!JKRHeap::getAltAramStartAdr(),"teardown clears borrowed pointers");
    HeapMemoryWatcher::sRootHeapGDDR3=nullptr;
    require(ARGetSize()==0,"teardown releases ARAM service registration");
    require(configure_game_arenas(primary.data,primary.size,secondary.data,secondary.size),"reconfigure after teardown");
    require(release_game_arenas(),"release before root creation");
    require(galaxy::compat::configure_heap_arena(primary.data,primary.size),"released pending primary registration");
    require(galaxy::compat::reset_heap_arena_configuration(),"standalone primary registration cleanup");
}
}
int main() {
    exercise();
    rusage usage{}; require(getrusage(RUSAGE_SELF,&usage)==0,"memory usage query");
#ifdef __APPLE__
    const auto rss_mib=usage.ru_maxrss/1048576.0;
#else
    const auto rss_mib=usage.ru_maxrss/1024.0;
#endif
    std::printf("native Petari game root heaps and ARAM bounds passed; test max RSS %.2f MiB\n",rss_mib);
}
