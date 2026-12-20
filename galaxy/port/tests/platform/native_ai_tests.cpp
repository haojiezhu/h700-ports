#include "platform/native_ai.hpp"
#include "platform/native_threads.hpp"
#include <revolution/os.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <type_traits>
#include <vector>
using namespace galaxy::platform;
namespace {
void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"AI: %s\n",why);std::abort();}}
struct Backend:AudioBackend{
    AudioPull pull=nullptr;void* context=nullptr;unsigned rate=0,configurations=0,closes=0;
    void configure(unsigned hz,AudioPull p,void* data)override{check((hz==32028||hz==48043)&&p&&data,"SdlAudioOutput format contract");pull=p;context=data;rate=hz;++configurations;}
    void close()noexcept override{pull=nullptr;context=nullptr;++closes;}
    std::vector<std::int16_t> step(std::size_t frames){check(pull,"device open");std::vector<std::int16_t> output(frames*2,-9999);pull(context,output.data(),frames);return output;}
};
unsigned callbacks=0,gated=0;
bool stop_at_callback=false;
void complete(){++callbacks;if(galaxy::platform::thread_in_critical_section())++gated;if(stop_at_callback)AIStopDMA();}
void replaced(){}
void samples(const std::vector<std::int16_t>& actual,int left,int right){for(std::size_t i=0;i<actual.size();i+=2)check(actual[i]==left&&actual[i+1]==right,"native stereo samples, order and snapshot");}
}
int main(){
    static_assert(std::is_same<decltype(&AIInitDMA),void(*)(uintptr_t,u32)>::value);
    static_assert(std::is_same<decltype(AIGetDMAStartAddr()),uintptr_t>::value);
    Backend backend;
    {
        NativeAiBinding binding(backend);
        AIInit(nullptr);AIInit(nullptr);check(backend.configurations==1&&backend.rate==32028,"idempotent real device initialization");
        samples(backend.step(17),0,0);check(native_ai_stats().completions==0,"stopped stream has no fake DMA IRQ");
        alignas(32)std::array<s16,32> first,second;
        for(unsigned i=0;i<16;++i){first[2*i]=11;first[2*i+1]=101;second[2*i]=-22;second[2*i+1]=202;}
        const auto address=reinterpret_cast<uintptr_t>(first.data());check(address>UINT32_MAX,"full-width DMA pointer");
        AIInitDMA(address,64);check(AIGetDMAStartAddr()==address&&AIGetDMALength()==64,"actual native DMA address and byte count");
        first.fill(-7);
        check(AIRegisterDMACallback(complete)==nullptr,"initial DMA callback");AIStartDMA();
        samples(backend.step(5),101,11);check(callbacks==0,"no early callback");
        AIInitDMA(reinterpret_cast<uintptr_t>(second.data()),64);
        samples(backend.step(11),101,11);check(callbacks==1,"DMA completes after exactly16 stereo frames");
        check(gated==1,"the DMA callback runs inside the interrupt gate");
        samples(backend.step(16),202,-22);check(callbacks==2,"next programmed snapshot consumed before callback");
        check(AIRegisterDMACallback(replaced)==complete&&AIRegisterDMACallback(complete)==replaced,"callback replacement");
        stop_at_callback=true;auto stopped=backend.step(20);
        for(unsigned i=0;i<20;++i)check(stopped[2*i]==(i<16?202:0)&&stopped[2*i+1]==(i<16?-22:0),"callback stop silences remaining device frames");
        check(callbacks==3&&!native_ai_stats().running,"self-stop callback supported");
        check(native_ai_stats().waits==2&&native_ai_stats().repeats==2,"an unreprogrammed buffer is awaited, then replayed");
        samples(backend.step(64),0,0);check(callbacks==3,"no completions after stop");stop_at_callback=false;
        AISetDSPSampleRate(1);check(backend.rate==48043&&native_ai_stats().rate_index==1,"48k selector, primary JAS clock factor");
        stop_native_ai();check(!backend.pull&&!native_ai_stats().initialized,"drain before service/data teardown");
        AIInit(nullptr);check(backend.rate==32028&&AIRegisterDMACallback(nullptr)==nullptr,"fresh initialization after drained stop");
        AIStopDMA();
    }
    check(!backend.pull,"binding destruction drains backend");
    std::puts("native AI on starlet::ai: full-width DMA, exact sample completion, R/L conversion, snapshots, gate, stop and rates passed");
}
