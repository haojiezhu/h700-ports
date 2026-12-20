#include "game/native_fatal.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <Game/System/GameSystemException.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <JSystem/JUtility/JUTDirectPrint.hpp>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
namespace{void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"fatal: %s\n",why);std::abort();}}}
int main(){
    alignas(64)static std::array<u8,1<<20> arena;
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"game heap arena");auto* heap=JKRExpHeap::createRoot(1,false);require(heap,"real game root");
    const auto original=std::get_terminate();{galaxy::compat::HeapAllocationScope game(heap);GameSystemException::init();}const auto active=std::get_terminate();
    auto* printer=JUTDirectPrint::getManager();require(printer,"actual normal-render direct-print singleton initialized");
    require(!JKRHeap::findFromRoot(printer),"direct-print object uses host storage under a live game allocation scope");
    heap->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"game arena release");printer->changeFrameBuffer(nullptr,640,456);require(active!=original,"native exception handler installed");GameSystemException::init();require(std::get_terminate()==active&&JUTDirectPrint::getManager()==printer,"idempotent setup");
    for(unsigned kind=0;kind<2;++kind){int descriptors[2];require(pipe(descriptors)==0,"pipe");const auto child=fork();require(child>=0,"fork");
        if(!child){rlimit zero{0,0};setrlimit(RLIMIT_CORE,&zero);close(descriptors[0]);dup2(descriptors[1],STDERR_FILENO);close(descriptors[1]);if(!kind)JUTException::panic_f("native.cpp",25,"message %s %d","value",17);else{try{throw std::runtime_error("actual startup failure");}catch(...){std::terminate();}}_exit(1);}
        close(descriptors[1]);std::array<char,512> output{};std::size_t used=0;for(;;){const auto n=read(descriptors[0],output.data()+used,output.size()-used-1);if(n<=0)break;used+=n;if(used+1==output.size())break;}close(descriptors[0]);int status=0;require(waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT,"real fatal termination");
        require(std::strstr(output.data(),kind?"actual startup failure":"native.cpp:25 native game panic: message value 17"),"native error context preserved");
    }
    galaxy::platform::stop_native_exception_reporting();require(std::get_terminate()==original,"prior handler restored");require(!JUTDirectPrint::getManager(),"owned direct-print lifetime ends at shutdown");
    JUTDirectPrint borrowed;JUTDirectPrint::sDirectPrint=&borrowed;GameSystemException::init();galaxy::platform::stop_native_exception_reporting();require(JUTDirectPrint::getManager()==&borrowed,"external primary singleton ownership preserved");JUTDirectPrint::sDirectPrint=nullptr;std::puts("native SDK panic, uncaught exception reporting and lifetime passed");
}
