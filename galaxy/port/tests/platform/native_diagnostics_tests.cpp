#include "platform/native_diagnostics.hpp"
#include <nw4r/db/assert.h>
#include <array>
#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
namespace{
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"diagnostic: %s\n",why);std::abort();}}
void report(const char* format,...){va_list args;va_start(args,format);nw4r::db::VPanic("native.cpp",42,format,args,false);va_end(args);}
}
int main(){
    report("nonhalting %s %d","message",7);
    int descriptors[2];require(pipe(descriptors)==0,"pipe");const auto child=fork();require(child>=0,"fork");
    if(!child){rlimit zero{0,0};setrlimit(RLIMIT_CORE,&zero);close(descriptors[0]);dup2(descriptors[1],STDERR_FILENO);close(descriptors[1]);nw4r::db::Panic("native.cpp",123,"fatal %s %d","message",9);_exit(1);}
    close(descriptors[1]);std::array<char,512> output{};std::size_t used=0;
    while(used+1<output.size()){auto n=read(descriptors[0],output.data()+used,output.size()-used-1);if(n<=0)break;used+=n;}
    close(descriptors[0]);int status=0;require(waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT,"actual native fatal termination");
    require(std::strstr(output.data(),"native.cpp:123 Panic: fatal message 9"),"typed variadic diagnostic retained before abort");
    std::puts("native formatted reporting and fatal abort passed");
}
