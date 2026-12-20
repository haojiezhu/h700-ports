#include "game/native_home_menu.hpp"
#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/draw.hpp"
#include <Game/System/HomeButtonMenuWrapper.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#undef gx
namespace{
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"HOME menu: %s\n",why);std::abort();}}
unsigned effects=0;int sound(int type,int){require(type==HBMSEV_PLAY_SOUND,"SDK sound event");++effects;return HBMSEV_RET_PLAY_SOUND;}
struct Sink:starlet::gx::CommandSink{
    unsigned draws=0,vertices=0;
    bool draw(const starlet::gx::State& state,const starlet::gx::Draw& draw,starlet::gx::MemoryReader& memory)override{
        const auto captured=starlet::gx::capture_draw(state,draw,memory);require(bool(captured),"real SDK menu draw capture");
        const auto pipeline=starlet::gx::plan_gles_draw(*captured.packet);
        if(!pipeline)std::fprintf(stderr,"menu pipeline: %s\n",pipeline.status.message.c_str());
        require(bool(pipeline),"menu belongs to the actual GLES rendering domain");++draws;vertices+=draw.vertex_count;return true;
    }
    bool bp_write(const starlet::gx::State&,std::uint8_t,std::uint32_t)override{return true;}
    bool invalidate_vertices()override{return true;}
};
}
int main(){
    RSO::setupRsoHomeButtonMenu();HBMDataInfo info{};info.sound_callback=sound;RSO::HBMCreate(&info);RSO::HBMSetAdjustFlag(0);
    HBMControllerData controllers{};KPADStatus pad{};controllers.wiiCon[0].kpad=&pad;
    auto press=[&](u32 button){pad.trig=button;RSO::HBMCalc(&controllers);};
    RSO::HBMInit();press(WPAD_BUTTON_HOME);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_NULL,"opening HOME trigger ignored once");
    const auto geometry=galaxy::platform::home_menu_geometry();require(!geometry.empty()&&geometry.size()%3==0&&geometry.size()<65536,"bounded real pause-menu triangles");
    for(const auto& v:geometry)require(std::isfinite(v.x)&&std::isfinite(v.y)&&v.x>=-1&&v.x<=1&&v.y>=-1&&v.y<=1&&v.a==255,"valid menu geometry");
    {Sink sink;galaxy::gx::NativeGx context(sink);galaxy::gx::NativeGxBinding binding(context);RSO::HBMDraw();require(context.finish()&&context.error()==galaxy::gx::NativeError::none&&sink.draws==1&&sink.vertices==geometry.size(),"actual SDK-to-GLES menu draw path");}
    press(WPAD_BUTTON_B);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_HOMEBTN&&galaxy::platform::home_menu_geometry().empty(),"cancel/resume lifecycle");
    RSO::HBMInit();press(WPAD_BUTTON_DOWN);press(WPAD_BUTTON_A);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_NULL,"restart requires confirmation");press(WPAD_BUTTON_A);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_BTN2,"restart returns actual game selection");
    RSO::HBMInit();press(WPAD_BUTTON_UP);press(WPAD_BUTTON_A);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_NULL,"exit requires confirmation");press(WPAD_BUTTON_A);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_BTN1,"exit returns actual game selection");
    pad.dev_type=WPAD_DEV_FREESTYLE;auto stick=[&](float y){pad.trig=0;pad.ex_status.fs.stick.y=y;RSO::HBMCalc(&controllers);};
    stick(-1);RSO::HBMInit();stick(-1);stick(0);press(WPAD_BUTTON_A);require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_HOMEBTN,"stick held while opening does not move the selection");
    RSO::HBMInit();stick(0);stick(-1);stick(-1);stick(0);stick(-1);stick(0);press(WPAD_BUTTON_A);press(WPAD_BUTTON_A);
    require(RSO::HBMGetSelectBtnNum()==HBM_SELECT_BTN1,"stick edges move the selection once each");
        require(effects>=7,"real sound callback dispatch");galaxy::platform::shutdown_native_home_menu();std::puts("native HOME menu state, controls and bounded geometry passed");
}
