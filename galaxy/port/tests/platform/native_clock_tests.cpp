#include "platform/native_clock.hpp"
#include <revolution/os.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <time.h>

namespace {
void require(bool value, const char* reason) {
    if (!value) { std::fprintf(stderr, "Clock test failed: %s\n", reason);std::abort(); }
}
void calendar(std::int64_t seconds, std::uint32_t nanos, int year, int month, int day, int hour, int minute, int second, int weekday) {
    std::int64_t ticks;
    require(galaxy::platform::unix_time_to_wii_ticks(seconds,nanos,ticks),"calendar fixture conversion");
    OSCalendarTime date{};OSTicksToCalendarTime(ticks,&date);
    require(date.year==year&&date.mon==month-1&&date.mday==day&&date.hour==hour&&date.min==minute&&date.sec==second&&date.wday==weekday,"actual Petari calendar fields");
    require(date.msec==static_cast<int>(nanos/1000000)&&date.usec==static_cast<int>(nanos/1000%1000),"Petari fractional calendar fields");
}
}
int main() {
    using galaxy::platform::unix_time_to_wii_ticks;
    constexpr auto frequency=galaxy::platform::wii_ticks_per_second;
    require(__OSBusClock==243000000&&OS_BUS_CLOCK_SPEED==243000000&&OS_TIMER_CLOCK==frequency&&OS_TIME_SPEED==frequency,"both SDK frequency interfaces agree");
    std::int64_t ticks=19;
    require(unix_time_to_wii_ticks(946684800,0,ticks)&&ticks==0,"Wii epoch");
    require(unix_time_to_wii_ticks(946684800,500000000,ticks)&&ticks==frequency/2,"integer fractional conversion");
    require(unix_time_to_wii_ticks(946684799,500000000,ticks)&&ticks==-frequency/2,"negative epoch conversion");
    ticks=19;require(!unix_time_to_wii_ticks(0,1000000000,ticks)&&ticks==19,"invalid nanoseconds preserve result");
    require(!unix_time_to_wii_ticks(INT64_MAX,0,ticks)&&!unix_time_to_wii_ticks(INT64_MIN,0,ticks),"overflow rejected");
    calendar(0,0,1970,1,1,0,0,0,4);
    calendar(946684799,999000000,1999,12,31,23,59,59,5);
    calendar(946684800,123456000,2000,1,1,0,0,0,6);
    calendar(951782400,0,2000,2,29,0,0,0,2);
    calendar(4107542400LL,0,2100,3,1,0,0,0,1);
    calendar(13574563200LL,0,2400,2,29,0,0,0,2);
    for(std::int64_t seconds=0;seconds<7258118400LL;seconds+=7919999){
        require(unix_time_to_wii_ticks(seconds,0,ticks),"calendar differential conversion");
        OSCalendarTime actual{};OSTicksToCalendarTime(ticks,&actual);
        time_t input=static_cast<time_t>(seconds);tm expected{};require(gmtime_r(&input,&expected),"UTC reference");
        require(actual.year==expected.tm_year+1900&&actual.mon==expected.tm_mon&&actual.mday==expected.tm_mday&&actual.yday==expected.tm_yday&&actual.wday==expected.tm_wday,"calendar differential over centuries");
    }
    galaxy::platform::start_native_clock();
    const auto before=OSGetTime();
    const auto steady_before=std::chrono::steady_clock::now();
    OSSleepTicks(OSMillisecondsToTicks(20));
    const auto steady_after=std::chrono::steady_clock::now();
    const auto after=OSGetTime();
    const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(steady_after-steady_before).count();
    require(after-before>=OSMillisecondsToTicks(19)&&elapsed>=19000&&elapsed<2000000,"thread sleep uses native clock frequency");
    require(std::llabs((after-before)*1000000/frequency-elapsed)<50000,"tick duration agrees with monotonic duration");
    const auto low_before=OSGetTime();const auto low=OSGetTick();const auto low_after=OSGetTime();
    require(static_cast<u32>(low-static_cast<u32>(low_before))<=static_cast<u32>(low_after-low_before),"low32 tick projection across wrap");
    require(__OSTimeToSystemTime(-1234)==-1234&&__OSGetSystemTime()>=after,"zero native system bias");
    timespec wall{};require(!clock_gettime(CLOCK_REALTIME,&wall),"reference wall clock");
    require(unix_time_to_wii_ticks(wall.tv_sec,wall.tv_nsec,ticks)&&std::llabs(OSGetTime()-ticks)<frequency,"clock initially calibrated to UTC");
    std::array<std::thread,4> readers;
    for(auto& reader:readers)reader=std::thread([]{
        auto last=OSGetTime();for(unsigned i=0;i<20000;++i){const auto next=OSGetTime();require(next>=last,"concurrent time never decreases");last=next;}
    });
    for(auto& reader:readers)reader.join();
    std::puts("Native Wii-frequency clock and actual Petari calendar tests passed");
}
