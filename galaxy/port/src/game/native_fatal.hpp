#pragma once
#include <cstdarg>
namespace galaxy::platform {
[[noreturn]] void native_fatal(const char* file,int line,const char* format,va_list);
void start_native_exception_reporting();
void stop_native_exception_reporting() noexcept;
}
