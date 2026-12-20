#include "game/native_fatal.hpp"
#include "compat/native_heap.hpp"
#include <Game/System/GameSystemException.hpp>
#include <JSystem/JUtility/JUTException.hpp>
#include <JSystem/JUtility/JUTDirectPrint.hpp>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>

namespace {
std::mutex report_mutex;std::terminate_handler previous=nullptr;bool installed=false;
JUTDirectPrint* owned_print=nullptr;
[[noreturn]] void terminate_game() noexcept{
    if(auto error=std::current_exception()){
        try{std::rethrow_exception(error);}catch(const std::exception& e){std::fprintf(stderr,"uncaught native game exception: %s\n",e.what());}catch(...){std::fputs("uncaught native game exception\n",stderr);}
    }else std::fputs("native game terminated without an active exception\n",stderr);
    std::fflush(stderr);std::abort();
}
}
namespace galaxy::platform {
[[noreturn]] void native_fatal(const char* file,int line,const char* format,va_list arguments){
    std::fprintf(stderr,"%s:%d native game panic: ",file?file:"(unknown)",line);std::vfprintf(stderr,format,arguments);std::fputc('\n',stderr);std::fflush(stderr);std::abort();
}
void start_native_exception_reporting(){std::lock_guard<std::mutex> lock(report_mutex);if(!installed){previous=std::set_terminate(terminate_game);installed=true;}}
void stop_native_exception_reporting()noexcept{
    std::lock_guard<std::mutex> lock(report_mutex);if(!installed)return;
    if(std::get_terminate()==terminate_game)std::set_terminate(previous);installed=false;previous=nullptr;
    if(owned_print){if(JUTDirectPrint::sDirectPrint==owned_print)JUTDirectPrint::sDirectPrint=nullptr;delete owned_print;owned_print=nullptr;}
}
}
extern "C" {
void OSReport(const char* format,...){va_list args;va_start(args,format);std::vfprintf(stderr,format,args);va_end(args);}
void OSVReport(const char* format,va_list args){std::vfprintf(stderr,format,args);}
void OSRegisterVersion(const char* version){if(version)OSReport("%s\n",version);}
void OSPanic(const char* file,int line,const char* format,...){va_list args;va_start(args,format);galaxy::platform::native_fatal(file,line,format,args);}
}
void JUTException::panic_f_va(const char* file,int line,const char* format,va_list args){galaxy::platform::native_fatal(file,line,format,args);}
void JUTException::panic_f(const char* file,int line,const char* format,...){va_list args;va_start(args,format);panic_f_va(file,line,format,args);}
void* GameSystemException::sMapFileUsingBuffer=nullptr;
void GameSystemException::init(){
    {
        galaxy::compat::HostAllocationScope host;
        std::lock_guard<std::mutex> lock(report_mutex);
        if(!JUTDirectPrint::sDirectPrint)owned_print=JUTDirectPrint::start();
    }
    galaxy::platform::start_native_exception_reporting();
}
void GameSystemException::handleException(OSError error,OSContext*,u32 status,u32 address){
    OSPanic("native game",error,"console error callback %u, status=%u address=%u",unsigned(error),unsigned(status),unsigned(address));
}
