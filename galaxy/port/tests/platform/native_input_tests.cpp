#include "platform/native_input.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <revolution/kpad.h>
#include <array>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
namespace {
void require(bool ok, const char* why) { if (!ok) { std::fprintf(stderr,"input: %s\n",why); std::abort(); } }
JKRExpHeap* work_heap;
void* allocate(u32 bytes) { return work_heap->alloc(bytes,32); }
u8 release(void* storage) { work_heap->free(storage); return 1; }
unsigned connects=0, extensions=0, infos=0, dpds=0;
const auto callback_owner=std::this_thread::get_id();
void extension(s32 channel,s32 type) { require(std::this_thread::get_id()==callback_owner,"extension callback owner"); require(channel==0&&type==WPAD_DEV_FREESTYLE,"extension callback payload"); ++extensions; }
void connect(s32 channel,s32 result) { require(std::this_thread::get_id()==callback_owner,"connection callback owner"); require(channel==0,"connection channel"); if(result==WPAD_ERR_NONE) WPADSetExtensionCallback(channel,extension); ++connects; }
void info(s32 channel,s32 result) { require(std::this_thread::get_id()==callback_owner,"info callback owner"); require(channel==0&&result==WPAD_ERR_NONE,"deferred info result"); ++infos; }
void dpd(s32 channel,s32 result){require(std::this_thread::get_id()==callback_owner&&channel==0&&result==WPAD_ERR_NONE,"deferred DPD callback owner and result");++dpds;}
struct Backend : galaxy::platform::InputBackend {
    std::uint64_t now=0;
    std::array<WPADFSStatus,4> raw{};
    const std::thread::id thread=std::this_thread::get_id();
    unsigned calls=0, motors=0, clocks=0, polls=0;
    void poll(std::uint64_t when)override{require(std::this_thread::get_id()==thread&&when==now,"observation occurs once at current owner time");++polls;}
    void pointer_sensor_height(unsigned,float)override{require(std::this_thread::get_id()==thread,"sensor configuration delivered by owner");}
    Backend() { for(auto& value:raw) { value.dev=WPAD_DEV_NOT_FOUND;value.err=WPAD_ERR_NO_CONTROLLER; } }
    std::uint64_t monotonic_ns() override { require(std::this_thread::get_id()==thread,"clock queried only by device owner");++clocks;return now; }
    WPADFSStatus sample(unsigned channel,std::uint64_t when) override { require(std::this_thread::get_id()==thread,"samples queried only by device owner");require(when<=now,"no future sample"); ++calls; return raw.at(channel); }
    void rumble(unsigned channel,bool on) override { require(std::this_thread::get_id()==thread,"motor called only by device owner"); if(channel==0&&on) ++motors; }
    u8 battery(unsigned) override { require(std::this_thread::get_id()==thread,"battery queried only by device owner");return WPAD_BATTERY_LEVEL_MEDIUM; }
};
}
int main() {
    alignas(64) std::array<unsigned char,1024*1024> arena{};
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"arena setup");
    auto* root=JKRExpHeap::createRoot(1,false);
    require(root,"root heap");
    work_heap=JKRExpHeap::create(WPADGetWorkMemorySize()+0xd0,root,false);
    require(work_heap,"actual Petari WPad heap budget");
    const auto before=work_heap->getTotalFreeSize();
    Backend backend;
    {
        galaxy::platform::NativeInputBinding binding(backend);
        std::thread initializer([]{WPADRegisterAllocator(allocate,release);KPADInit();WPADSetAutoSleepTime(10);});initializer.join();
        require(backend.clocks==0&&backend.calls==0,"worker initialization does not access backend clock or samples");
        require(work_heap->getTotalFreeSize()<before,"registered heap owns native state");
        WPADSetConnectCallback(0,connect);
        std::array<KPADStatus,121> output{};
        require(KPADRead(0,output.data(),120)==0,"first read arms sampling");
        backend.raw[0].dev=WPAD_DEV_FREESTYLE;backend.raw[0].err=WPAD_ERR_NONE;
        backend.raw[0].accZ=100;backend.raw[0].fsAccZ=100;
        backend.raw[0].button=WPAD_BUTTON_A|WPAD_BUTTON_Z;
        backend.raw[0].fsStickX=71;
        backend.raw[0].obj[0]={410,384,10,0};backend.raw[0].obj[1]={614,384,10,1};
        backend.now+=5000000;
        auto count=KPADRead(0,output.data(),120);
        require(count==1&&connects==1&&extensions==1,"deferred connection and extension dispatch");
        backend.now+=15000000;count=KPADRead(0,output.data(),120);
        require(count==3&&output[0].dev_type==WPAD_DEV_FREESTYLE,"actual KPAD sample history");
        require((output[0].hold&(WPAD_BUTTON_A|WPAD_BUTTON_Z))==(WPAD_BUTTON_A|WPAD_BUTTON_Z),"Remote and Nunchuk buttons");
        require(std::fabs(output[0].ex_status.fs.stick.x-1)<.001f&&std::fabs(output[0].ex_status.fs.stick.y)<.001f,"original stick clamping");
        require(std::isfinite(output[0].acc_value)&&output[0].acc_value>.9f,"original acceleration processing");
        backend.raw[0].button=WPAD_BUTTON_B;
        backend.now+=5000000;count=KPADRead(0,output.data(),1);
        require(count==1&&(output[0].trig&WPAD_BUTTON_B)&&(output[0].release&WPAD_BUTTON_A),"actual SDK edge transitions");
        backend.now+=5000000;KPADRead(0,output.data(),1);
        require(!(output[0].trig&WPAD_BUTTON_B),"held button not retriggered");
        for(unsigned i=0;i<30;++i) { backend.now+=5000000;KPADRead(0,output.data(),1); }
        require(output[0].dpd_valid_fg>0&&std::isfinite(output[0].pos.x)&&std::isfinite(output[0].pos.y),"original infrared solver gets valid pointer");
        const auto old_acc=output[0].acc.x;
        backend.raw[0].accX=-300;backend.now+=5000000;KPADRead(0,output.data(),1);
        require(output[0].acc.x!=old_acc&&output[0].acc_speed>0,"motion sample reaches original acceleration history");
        WPADInfo information{};
        require(WPADGetInfoAsync(0,&information,info)==WPAD_ERR_NONE&&infos==0,"info request is deferred");
        backend.now+=5000000;KPADRead(0,output.data(),1);
        require(infos==1&&information.attach&&information.battery==WPAD_BATTERY_LEVEL_MEDIUM,"real backend info");
        require(!WPADIsSpeakerEnabled(0)&&!WPADCanSendStreamData(0)&&WPADControlSpeaker(0,1,nullptr)==WPAD_ERR_NOPERM,"unsupported remote speaker does not claim success");
        WPADControlMotor(0,WPAD_MOTOR_RUMBLE);require(backend.motors==1,"backend rumble dispatch");
        const auto calls=backend.calls,polls=backend.polls;backend.now+=10000000000ull;output[120].hold=0xdeadbeef;
        count=KPADRead(0,output.data(),121);
        require(count==120&&backend.calls-calls==480&&backend.polls-polls==1&&output[120].hold==0xdeadbeef,"bounded catch-up and destination span");
        WPADDisconnect(0);backend.now+=5000000;KPADRead(0,output.data(),1);
        u32 type;require(WPADProbe(0,&type)==WPAD_ERR_NO_CONTROLLER&&type==WPAD_DEV_NOT_FOUND&&connects==2,"disconnect persists while provider stays connected");
        backend.now+=5000000;KPADRead(0,output.data(),1);require(connects==2,"no synthetic reconnect");
        backend.raw[0].err=WPAD_ERR_NO_CONTROLLER;backend.now+=5000000;KPADRead(0,output.data(),1);
        backend.raw[0].err=WPAD_ERR_NONE;backend.now+=5000000;KPADRead(0,output.data(),1);require(connects==3,"physical reconnect");
        const auto prior_motors=backend.motors,prior_calls=backend.calls,prior_clocks=backend.clocks;
        WPADInfo worker_information{};bool poll_rejected=false;
        std::thread worker([&]{
            u32 device;require(WPADGetStatus()==WPAD_STATE_SETUP&&WPADProbe(0,&device)==WPAD_ERR_NONE&&device==WPAD_DEV_FREESTYLE,"worker cached controller query");
            WPADFSStatus raw{};WPADRead(0,&raw);require(raw.err==WPAD_ERR_NONE,"worker cached raw sample");
            WPADControlMotor(0,WPAD_MOTOR_RUMBLE);
            require(WPADControlDpd(0,1,dpd)==WPAD_ERR_NONE&&WPADControlDpd(0,1,dpd)==WPAD_ERR_BUSY,"worker DPD callback is bounded and deferred");
            require(WPADGetInfoAsync(0,&worker_information,info)==WPAD_ERR_NONE,"worker info request");
            std::array<KPADStatus,1> cached;KPADRead(0,cached.data(),1);
            try{galaxy::platform::pump_native_input();}catch(const std::logic_error&){poll_rejected=true;}
        });worker.join();
        require(poll_rejected&&backend.motors==prior_motors&&backend.calls==prior_calls&&backend.clocks==prior_clocks&&dpds==0,"worker SDK access never invokes owner backend or callbacks");
        backend.now+=5000000;KPADRead(0,output.data(),1);
        require(dpds==1&&infos==2&&worker_information.attach&&backend.motors==prior_motors+1,"owner pump delivers worker requests");
        std::atomic<bool> ready{false};
        std::thread reader([&]{ready=true;for(unsigned i=0;i<400;++i){
            u32 device;require(WPADProbe(0,&device)==WPAD_ERR_NONE,"concurrent cached probe");
            WPADFSStatus raw{};WPADRead(0,&raw);require(raw.err==WPAD_ERR_NONE,"concurrent cached raw read");
            KPADSetPosParam(0,0,1);KPADSetAccParam(0,0,1);WPADSetAutoSleepTime(10);
            std::array<KPADStatus,2> cached{};cached[1].hold=0xdeadbeef;
            const auto count=KPADRead(0,cached.data(),1);require(count>=0&&count<=1&&cached[1].hold==0xdeadbeef,"concurrent processed read bounds");
        }});
        while(!ready.load())std::this_thread::yield();
        for(unsigned i=0;i<400;++i){backend.now+=5000000;KPADRead(0,output.data(),1);}reader.join();
        bool rejected=false;try{KPADRead(-1,output.data(),1);}catch(const std::invalid_argument&){rejected=true;}require(rejected,"invalid channel rejects before SDK indexing");
        galaxy::platform::stop_native_input();require(work_heap->getTotalFreeSize()==before,"work storage released before heaps");
        WPADRegisterAllocator(allocate,release);KPADInit();galaxy::platform::stop_native_input();require(work_heap->getTotalFreeSize()==before,"second input lifetime");
    }
    root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"heap shutdown");
    std::puts("native raw input and actual Petari KPAD buttons, stick, pointer, acceleration, callbacks and lifetimes passed");
}
