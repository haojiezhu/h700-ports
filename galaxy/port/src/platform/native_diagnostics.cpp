#include "platform/native_diagnostics.hpp"
#include <nw4r/db/assert.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

namespace nw4r::db {
__attribute__((weak)) void VPanic(const char* file,int line,const char* format,va_list arguments,bool halt){
    std::fprintf(stderr,"%s:%d Panic: ",file?file:"(unknown)",line);
    std::vfprintf(stderr,format,arguments);
    std::fputc('\n',stderr);std::fflush(stderr);
    if(halt)std::abort();
}
__attribute__((weak)) void Panic(const char* file,int line,const char* format,...){
    va_list arguments;va_start(arguments,format);VPanic(file,line,format,arguments,true);va_end(arguments);std::abort();
}
}
