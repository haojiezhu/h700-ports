#pragma once
#include <cstdarg>
namespace nw4r::db {
void VPanic(const char* file,int line,const char* format,va_list arguments,bool halt);
}
