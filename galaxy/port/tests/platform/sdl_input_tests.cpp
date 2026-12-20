#include "platform/sdl_input.hpp"
#include "platform/cutscene_skip.hpp"
#include "platform/native_system.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <revolution/kpad.h>
#include <array>
#include <SDL.h>
#include <cmath>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
// The handheld's printed labels by SDL place: A right, B below, X above, Y left.
constexpr auto label_a=SDL_CONTROLLER_BUTTON_B,label_b=SDL_CONTROLLER_BUTTON_A,label_x=SDL_CONTROLLER_BUTTON_Y,label_y=SDL_CONTROLLER_BUTTON_X;
void require(bool ok, const char* message) { if (!ok) { std::fprintf(stderr,"SDL input: %s (%s)\n",message,SDL_GetError()); std::abort(); } }
using SetButton=int (*)(SDL_Joystick*,int,Uint8);
using SetAxis=int (*)(SDL_Joystick*,int,Sint16);
JKRExpHeap* work_heap=nullptr;
void* input_allocate(u32 bytes){return work_heap->alloc(bytes,32);}
u8 input_release(void* p){work_heap->free(p);return 1;}
struct TimedInput:galaxy::platform::InputBackend {
    galaxy::platform::SdlInput sdl;
    std::uint64_t now=0;unsigned polls=0;
    TimedInput(unsigned sticks):sdl(sticks){}
    std::uint64_t monotonic_ns()override{return now;}
    void poll(std::uint64_t time)override{++polls;sdl.poll(time);}
    void pointer_sensor_height(unsigned channel,float height)override{sdl.pointer_sensor_height(channel,height);}
    WPADFSStatus sample(unsigned channel,std::uint64_t time)override{return sdl.sample(channel,time);}
};
void verify_kpad_pointer(int index,SDL_Joystick* joystick,SetButton set_button,SetAxis set_axis){
    for(int i=0;i<SDL_CONTROLLER_BUTTON_MAX;++i)set_button(joystick,i,0);
    for(int i=0;i<SDL_CONTROLLER_AXIS_MAX;++i)set_axis(joystick,i,0);
    set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,-32768);set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,-32768);
    alignas(64)std::array<unsigned char,1024*1024> arena{};
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"pointer fixture arena");
    auto* root=JKRExpHeap::createRoot(1,false);require(root,"pointer fixture root");
    work_heap=JKRExpHeap::create(WPADGetWorkMemorySize()+0xd0,root,false);require(work_heap,"pointer fixture work heap");
    {
        TimedInput input(0);galaxy::platform::NativeInputBinding binding(input);
        WPADRegisterAllocator(input_allocate,input_release);KPADInit();
        KPADSetPosParam(0,0,1);KPADSetHoriParam(0,0,1);KPADSetDistParam(0,0,1);
        std::array<KPADStatus,120> output{};KPADRead(0,output.data(),120);
        auto read=[&](std::uint64_t elapsed){input.now+=elapsed;return KPADRead(0,output.data(),120);};
        for(unsigned i=0;i<60;++i)read(5000000);
        require(output[0].dpd_valid_fg==2&&std::abs(output[0].pos.x)<.01f&&std::abs(output[0].pos.y)<.01f,
                "SDL neutral pointer is centered through original KPAD aiming calibration");
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        const auto polls=input.polls;const auto count=read(500000000);
        require(count==100&&input.polls-polls==1,"one current physical observation supplies bounded KPAD history");
        require(output[0].pos.x>.04f&&output[0].pos.x<.10f&&std::abs(output[0].pos.y)<.01f,
                "newly observed aim is not retroactively integrated across stalled history");
        require(std::abs(output[0].ex_status.fs.stick.x)<.001f,"pointer modifier suppresses movement");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,0);set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_UP,1);read(200000000);
        require(output[0].pos.y<-.04f&&output[0].pos.y>-.10f,"physical Up moves toward the top of the game screen");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        for(unsigned i=0;i<20;++i)read(50000000);
        auto at_corner=[&]{require(output[0].dpd_valid_fg==2&&output[0].pos.x>.98f&&output[0].pos.x<1.01f&&
            output[0].pos.y<-.98f&&output[0].pos.y>-1.01f,"normalized aim reaches a valid screen corner without overshoot");};
        at_corner();
        for(float height:{.35f,0.f,-.35f}){KPADSetSensorHeight(0,height);read(50000000);at_corner();}
    }
    root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"pointer fixture teardown");work_heap=nullptr;
}

}
// Mirrors WPadHVSwing: a swing while the latest acceleration is at least 1 g away
// from the sample 20 before it, checked once per frame; Mario spins on its rising edge.
void verify_kpad_spin(int index,SDL_Joystick* joystick,SetButton set_button,SetAxis set_axis){
    for(int i=0;i<SDL_CONTROLLER_BUTTON_MAX;++i)set_button(joystick,i,0);
    for(int i=0;i<SDL_CONTROLLER_AXIS_MAX;++i)set_axis(joystick,i,0);
    set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,-32768);set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,-32768);
    alignas(64)std::array<unsigned char,1024*1024> arena{};
    require(galaxy::compat::configure_heap_arena(arena.data(),arena.size()),"spin fixture arena");
    auto* root=JKRExpHeap::createRoot(1,false);require(root,"spin fixture root");
    work_heap=JKRExpHeap::create(WPADGetWorkMemorySize()+0xd0,root,false);require(work_heap,"spin fixture work heap");
    {
        TimedInput input(2);galaxy::platform::NativeInputBinding binding(input);
        WPADRegisterAllocator(input_allocate,input_release);KPADInit();
        KPADSetAccParam(0,0,.15f);  // WPadAcceleration's smoothing
        std::array<KPADStatus,120> output{};KPADRead(0,output.data(),120);
        std::vector<Vec> history;unsigned swings=0;bool swinging=false;
        auto frame=[&]{
            input.now+=16666667;
            for(int i=KPADRead(0,output.data(),120)-1;i>=0;--i)history.push_back(output[i].acc);
            if(history.size()<=20)return;
            const auto& now=history.back();const auto& past=history[history.size()-21];
            const bool swing=std::hypot(now.x-past.x,now.y-past.y,now.z-past.z)>=1;
            swings+=swing&&!swinging;swinging=swing;
        };
        auto tap=[&](SDL_GameControllerButton button){set_button(joystick,button,1);frame();set_button(joystick,button,0);};
        for(unsigned i=0;i<60;++i)frame();
        require(swings==0,"no swing at rest");
        tap(label_x);for(unsigned i=0;i<60;++i)frame();
        require(swings==1&&!swinging,"one press reads as exactly one swing");
        tap(label_x);for(unsigned i=0;i<6;++i)frame();
        tap(label_x);for(unsigned i=0;i<60;++i)frame();
        require(swings==3,"a press during the ease-back is another single swing");
        set_button(joystick,label_x,1);for(unsigned i=0;i<60;++i)frame();
        require(swings==4,"holding the button spins once");
        set_button(joystick,label_x,0);
    }
    root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"spin fixture teardown");work_heap=nullptr;
}
int main() {
    // The production backend supports SDL 2.0.9; this fixture needs the runtime's newer virtual-device API.
    const auto attach = reinterpret_cast<int (*)(SDL_JoystickType,int,int,int)>(dlsym(RTLD_DEFAULT,"SDL_JoystickAttachVirtual"));
    const auto detach = reinterpret_cast<int (*)(int)>(dlsym(RTLD_DEFAULT,"SDL_JoystickDetachVirtual"));
    const auto set_button = reinterpret_cast<int (*)(SDL_Joystick*,int,Uint8)>(dlsym(RTLD_DEFAULT,"SDL_JoystickSetVirtualButton"));
    const auto set_axis = reinterpret_cast<int (*)(SDL_Joystick*,int,Sint16)>(dlsym(RTLD_DEFAULT,"SDL_JoystickSetVirtualAxis"));
    if (!(attach && detach && set_button && set_axis)) { std::puts("SKIP: SDL runtime lacks virtual-device API"); return 77; }
    require(SDL_Init(SDL_INIT_GAMECONTROLLER) == 0,"headless controller subsystem");
    const int index = attach(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (index < 0) { std::printf("SKIP: SDL virtual controllers unavailable: %s\n", SDL_GetError()); SDL_Quit(); return 77; }
    auto* joystick = SDL_JoystickOpen(index); require(joystick,"virtual joystick handle");
    auto release_all=[&]{for(int i=0;i<SDL_CONTROLLER_BUTTON_MAX;++i)set_button(joystick,i,0);for(int i=0;i<SDL_CONTROLLER_AXIS_MAX;++i)set_axis(joystick,i,0);
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,-32768);set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,-32768);};
    release_all();
    {
        galaxy::platform::SdlInput input;
        std::uint64_t time = 0;
        auto sample = [&] { time += 5000000; input.poll(time); return input.sample(0,time); };
        const auto neutral = sample();
        require(neutral.err == WPAD_ERR_NONE && neutral.dev == WPAD_DEV_FREESTYLE && neutral.accZ == 100 && neutral.fsAccZ == 100,"neutral connected Nunchuk");
        require(neutral.button == 0 && neutral.fsStickX == 0 && neutral.fsStickY == 0 && neutral.obj[0].x == 410 && neutral.obj[1].x == 614,"neutral buttons/stick/IR");
        require(input.sample(1,time).err == WPAD_ERR_NO_CONTROLLER,"unused ports disconnected");
        require(!set_button(joystick,SDL_CONTROLLER_BUTTON_A,1) && !set_button(joystick,SDL_CONTROLLER_BUTTON_B,1),"set A+B");
        auto raw = sample(); require(raw.button == (WPAD_BUTTON_A|WPAD_BUTTON_B),"actual SDL simultaneous A+B");
        release_all();
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        raw = sample(); require(raw.button == WPAD_BUTTON_B,"with two sticks the right trigger is B at once");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        for (unsigned i=0;i<20;++i) raw = sample();
        require(raw.button == 0 && raw.obj[0].x < neutral.obj[0].x,"right trigger plus D-pad aims and holds no B");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); release_all();
        set_button(joystick,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,1); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        raw = sample(); require(raw.button == (WPAD_BUTTON_A|WPAD_BUTTON_B),"right shoulder and trigger duplicate A and B");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_UP,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_A,"right trigger aiming holds no B");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_UP,0);
        set_button(joystick,label_a,1); set_button(joystick,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,0);
        raw = sample(); require(raw.button == (WPAD_BUTTON_A|WPAD_BUTTON_B),"releasing one A binding keeps A held");
        release_all(); set_button(joystick,label_a,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_A,"the right face button is A");
        release_all(); set_button(joystick,label_b,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_B,"the bottom face button is B");
        release_all();
        set_button(joystick,label_y,1); set_button(joystick,SDL_CONTROLLER_BUTTON_LEFTSHOULDER,1); set_button(joystick,label_x,1);
        raw = sample(); require(raw.button == (WPAD_BUTTON_C|WPAD_BUTTON_Z),"Y is C, left shoulder Z, X only shakes");
        release_all();
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1); set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_UP,1);
        raw = sample(); require(raw.button == (WPAD_BUTTON_RIGHT|WPAD_BUTTON_UP) && raw.fsStickX == 0 && raw.fsStickY == 0,"two-stick D-pad is the Remote's camera pad");
        release_all();
        set_axis(joystick,SDL_CONTROLLER_AXIS_LEFTX,-32768);
        raw = sample(); require(raw.fsStickX == -71 && raw.fsStickY == 0,"analog stick range");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_RIGHTX,32767);
        for (unsigned i=0;i<20;++i) raw = sample();
        const int fast = raw.obj[0].x - neutral.obj[0].x;
        set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); raw = sample();
        require(fast < 0 && raw.obj[0].x == neutral.obj[0].x && raw.obj[0].y == neutral.obj[0].y,"back recenters the pointer");
        require(galaxy::platform::cutscene_skip_held() && raw.button == 0,"back holds the cutscene skip and no game button");
        set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,0); sample();
        require(!galaxy::platform::cutscene_skip_held(),"releasing back releases the cutscene skip");
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,32767);
        for (unsigned i=0;i<20;++i) raw = sample();
        const int slow = raw.obj[0].x - neutral.obj[0].x;
        require(slow < 0 && slow * 2 > fast && raw.button == 0,"left trigger slows the pointer");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,0);
        galaxy::platform::set_pointer_speed(5); set_axis(joystick,SDL_CONTROLLER_AXIS_RIGHTX,32767);
        for (unsigned i=0;i<20;++i) raw = sample();
        const int faster = raw.obj[0].x - neutral.obj[0].x;
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,0);
        galaxy::platform::set_pointer_speed(1); set_axis(joystick,SDL_CONTROLLER_AXIS_RIGHTX,32767);
        for (unsigned i=0;i<20;++i) raw = sample();
        const int slower = raw.obj[0].x - neutral.obj[0].x;
        require(faster < fast && slower < 0 && slower > fast,"Pointer Speed scales the pointer");
        galaxy::platform::set_pointer_speed(3);
        release_all();
        bool backwards=false; try { input.poll(0); } catch(const std::invalid_argument&) { backwards=true; } require(backwards,"time validation");
    }
    {
        galaxy::platform::SdlInput input(2, galaxy::platform::ControlMap::defaults(true), true);
        require(input.analog_sticks() == 2,"a full mapping keeps both declared sticks");
        std::uint64_t time = 0;
        auto sample = [&] { time += 5000000; input.poll(time); return input.sample(0,time); };
        set_button(joystick,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,1);
        auto raw = sample(); require(raw.button == WPAD_BUTTON_B,"swapped right shoulder is B");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        raw = sample(); require(raw.button == WPAD_BUTTON_A,"swapped right trigger is A");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,32767);
        raw = sample(); require(raw.button == WPAD_BUTTON_Z,"swapped left trigger is Z");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_LEFTSHOULDER,1);
        raw = sample(); require(raw.button == 0,"swapped left shoulder only slows the pointer");
        release_all();
    }
    {
        // options.txt: jump=b, star_bit=a, spin=y, camera=l2, crouch=r1.
        auto controls = galaxy::platform::ControlMap::defaults();
        controls.buttons = {1u << 1, 1u << 0, 1u << 3, 1u << 6, 1u << 5};
        galaxy::platform::SdlInput input(2, controls);
        std::uint64_t time = 0;
        auto sample = [&] { time += 5000000; input.poll(time); return input.sample(0,time); };
        set_button(joystick,label_b,1);
        auto raw = sample(); require(raw.button == WPAD_BUTTON_A,"moved jump");
        release_all(); set_button(joystick,label_a,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_B,"moved Star Bit");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_Z,"moved crouch");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_LEFTSHOULDER,1); set_button(joystick,label_x,1);
        raw = sample(); require(raw.button == 0,"unbound buttons do nothing");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,32767);
        raw = sample(); require(raw.button == WPAD_BUTTON_C,"left trigger control without the D-pad");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_RIGHT,"left trigger control yields to the D-pad");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        raw = sample(); require(raw.button == 0,"an unbound right trigger only aims");
        release_all();
        bool spun = false;
        set_button(joystick,label_y,1);
        for (unsigned i=0;i<5;++i) { raw = sample(); spun |= raw.accX != 0; }
        require(spun && raw.button == 0,"moved spin shakes");
        release_all();
    }
    {
        // A one-stick handheld whose ANALOG_STICKS says two: its mapping leaves the right stick unbound.
        char guid[33]; SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(joystick),guid,sizeof guid);
        std::string buttons=std::string(guid)+",one stick,";
        for(int i=0;i<SDL_CONTROLLER_BUTTON_MAX;++i)
            buttons+=std::string(SDL_GameControllerGetStringForButton(SDL_GameControllerButton(i)))+":b"+std::to_string(i)+",";
        require(SDL_GameControllerAddMapping((buttons+"leftx:a0,lefty:a1,lefttrigger:a4,righttrigger:a5,").c_str())>=0,"one-stick mapping");
        galaxy::platform::SdlInput input(2);
        require(input.analog_sticks() == 1,"an unbound right stick leaves one stick before the first poll");
        std::uint64_t time = 0;
        auto sample = [&] { time += 5000000; input.poll(time); return input.sample(0,time); };
        const auto centre = sample();
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        auto raw = sample(); require(raw.button == 0,"an unbound right stick leaves the right trigger to aim");
        release_all(); galaxy::platform::set_menu_pointer(true);
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        for (unsigned i=0;i<20;++i) raw = sample();
        require(raw.button == WPAD_BUTTON_RIGHT && raw.obj[0].x < centre.obj[0].x,"an unbound right stick lets the menu D-pad aim");
        galaxy::platform::set_menu_pointer(false); release_all();
        require(SDL_GameControllerAddMapping((buttons+"leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,").c_str())>=0,"full mapping again");
        sample(); release_all();
    }
    {
        galaxy::platform::SdlInput input(0);
        require(input.analog_sticks() == 0,"bound sticks never exceed the declared count");
        std::uint64_t time = 0;
        auto sample = [&] { time += 5000000; input.poll(time); return input.sample(0,time); };
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        auto raw = sample(); require(raw.button == 0 && raw.fsStickX == 71 && raw.fsStickY == 0,"stickless D-pad movement");
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_UP,1);
        raw = sample(); require(raw.fsStickX == 50 && raw.fsStickY == 50,"circular diagonal bound");
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,32767);
        auto camera = sample(); require(camera.button == (WPAD_BUTTON_RIGHT|WPAD_BUTTON_UP) && camera.fsStickX == 0 && camera.fsStickY == 0,"stickless left trigger plus D-pad camera");
        set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERLEFT,-32768); set_axis(joystick,SDL_CONTROLLER_AXIS_TRIGGERRIGHT,32767);
        const auto aim = sample(); require(aim.button == 0 && aim.fsStickX == 0 && aim.fsStickY == 0 && aim.obj[0].x < raw.obj[0].x && aim.obj[0].y > raw.obj[0].y,"stickless right trigger plus D-pad pointer, no movement or B");
        for (unsigned i=0;i<400;++i) raw = sample();
        require(raw.obj[0].x >= 10 && raw.obj[1].x <= 1014 && raw.obj[0].y >= 34,"pointer clamped within sensor");
        release_all();
        set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); const auto centre = sample(); release_all();
        galaxy::platform::set_menu_pointer(true);
        set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        for (unsigned i=0;i<20;++i) raw = sample();
        require(raw.button == WPAD_BUTTON_RIGHT && raw.fsStickX == 0 && raw.obj[0].x < centre.obj[0].x,"menu D-pad aims without the trigger and stays the Remote's");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); release_all();
        set_axis(joystick,SDL_CONTROLLER_AXIS_LEFTY,-32768);
        for (unsigned i=0;i<20;++i) raw = sample();
        require(raw.obj[0].y > centre.obj[0].y && raw.fsStickY == 0,"menu left stick aims and leaves the Nunchuk stick at rest");
        release_all(); set_axis(joystick,SDL_CONTROLLER_AXIS_RIGHTX,32767); sample();
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_DPAD_RIGHT,1);
        raw = sample(); require(raw.button == WPAD_BUTTON_RIGHT && raw.fsStickX == 0,"a moved right stick leaves the stickless menu D-pad aiming");
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); release_all();
        set_axis(joystick,SDL_CONTROLLER_AXIS_LEFTX,-32768);
        for (unsigned i=0;i<20;++i) raw = sample();
        require(raw.obj[0].x > centre.obj[0].x && raw.fsStickX == 0,"with a right stick, the menu left stick still aims");
        set_axis(joystick,SDL_CONTROLLER_AXIS_RIGHTX,-32768);
        const auto both = sample(); const auto single = raw;
        require(both.obj[0].x - single.obj[0].x <= single.obj[0].x - centre.obj[0].x,"both sticks together aim no faster than one");
        galaxy::platform::set_menu_pointer(false);
        release_all(); set_button(joystick,SDL_CONTROLLER_BUTTON_BACK,1); sample(); release_all();
        set_axis(joystick,SDL_CONTROLLER_AXIS_LEFTX,-32768);
        raw = sample(); require(raw.fsStickX == -71 && raw.obj[0].x == centre.obj[0].x,"outside menus the left stick moves Mario only");
        release_all();
        verify_kpad_pointer(index,joystick,set_button,set_axis);
        verify_kpad_spin(index,joystick,set_button,set_axis);
        require(detach(index)==0,"disconnect virtual device");
        require(sample().err==WPAD_ERR_NO_CONTROLLER,"physical disconnect propagated");
    }
    SDL_JoystickClose(joystick); SDL_Quit();
    std::puts("SDL input: actual mapped buttons, two-stick and stickless D-pad roles, pointer modifiers, spin, bounds and disconnect passed without video/audio");
}
