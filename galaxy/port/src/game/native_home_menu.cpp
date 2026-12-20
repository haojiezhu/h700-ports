#include "game/native_home_menu.hpp"
#include "platform/native_system.hpp"
#include <Game/System/HomeButtonMenuWrapper.hpp>
#include <revolution/gx.h>
#include <array>
#include <cstring>
#include <stdexcept>
#include <thread>

namespace {
struct Menu {
    std::thread::id owner{};bool created=false,active=false,opening=false,confirming=false,wide=false;unsigned focus=0;int stick=0;
    HBMSelectBtnNum selection=HBM_SELECT_NULL;HBMSoundCallback sound=nullptr;
} menu;
void owner(){if(menu.owner!=std::this_thread::get_id())throw std::logic_error("HOME menu requires its game/render owner");}
void created(){owner();if(!menu.created)throw std::logic_error("HOME menu is not created");}
void sound(unsigned effect){if(menu.sound)menu.sound(HBMSEV_PLAY_SOUND,effect);}
std::array<u8,7> glyph(char c){
    switch(c){
    case 'C':return{14,17,16,16,16,17,14};case 'F':return{31,16,16,30,16,16,16};case 'N':return{17,25,25,21,19,19,17};case 'O':return{14,17,17,17,17,17,14};
    case 'A':return{14,17,17,31,17,17,17};case 'D':return{30,17,17,17,17,17,30};
    case 'E':return{31,16,16,30,16,16,31};case 'I':return{31,4,4,4,4,4,31};
    case 'M':return{17,27,21,21,17,17,17};case 'P':return{30,17,17,30,16,16,16};
    case 'R':return{30,17,17,30,20,18,17};case 'S':return{15,16,16,14,1,1,30};
    case 'T':return{31,4,4,4,4,4,4};case 'U':return{17,17,17,17,17,17,14};
    case 'X':return{17,17,10,4,10,17,17};default:return{};
    }
}
}
void RSO::setupRsoHomeButtonMenu(){
    if(menu.owner!=std::thread::id{})owner();menu=Menu{};menu.owner=std::this_thread::get_id();
}
void RSO::HBMCreate(const HBMDataInfo* info){owner();if(!info)throw std::invalid_argument("null HOME menu configuration");menu.created=true;menu.sound=info->sound_callback;}
void RSO::HBMInit(){created();menu.active=true;menu.opening=true;menu.confirming=false;menu.focus=0;menu.selection=HBM_SELECT_NULL;sound(HBMSE_HOME_BUTTON);}
void RSO::HBMCalc(const HBMControllerData* controllers){
    created();if(!controllers)throw std::invalid_argument("null HOME controllers");if(!menu.active)return;
    u32 trigger=0;int stick=0;
    for(const auto& controller:controllers->wiiCon)if(controller.kpad&&controller.kpad->wpad_err==0){
        trigger|=controller.kpad->trig;
        // The D-pad drives the Nunchuk stick on stickless handhelds, so the stick also moves the selection.
        if(controller.kpad->dev_type==WPAD_DEV_FREESTYLE){const float y=controller.kpad->ex_status.fs.stick.y;if(y>.5f)stick=1;else if(y<-.5f)stick=-1;}
    }
    const int moved=menu.opening||stick==menu.stick?0:stick;menu.stick=stick;
    if(menu.opening){trigger&=~WPAD_BUTTON_HOME;menu.opening=false;}
    if((trigger&WPAD_BUTTON_B)&&menu.confirming){menu.confirming=false;return;}
    if(trigger&(WPAD_BUTTON_HOME|WPAD_BUTTON_B)){menu.selection=HBM_SELECT_HOMEBTN;menu.active=false;sound(HBMSE_RETURN_APP);return;}
    if((trigger&WPAD_BUTTON_DOWN)||moved<0){menu.focus=(menu.focus+1)%3;menu.confirming=false;sound(HBMSE_FOCUS);}
    else if((trigger&WPAD_BUTTON_UP)||moved>0){menu.focus=(menu.focus+2)%3;menu.confirming=false;sound(HBMSE_FOCUS);}
    if(trigger&WPAD_BUTTON_A){if(menu.focus&&!menu.confirming){menu.confirming=true;sound(HBMSE_SELECT);return;}constexpr HBMSelectBtnNum choices[]{HBM_SELECT_HOMEBTN,HBM_SELECT_BTN2,HBM_SELECT_BTN1};menu.selection=choices[menu.focus];menu.active=false;sound(HBMSE_SELECT);}
}
HBMSelectBtnNum RSO::HBMGetSelectBtnNum(){created();return menu.selection;}
void RSO::HBMSetAdjustFlag(int wide){created();menu.wide=wide!=0;}
void RSO::HBMStartBlackOut(){created();menu.active=false;}
namespace galaxy::platform {
void shutdown_native_home_menu()noexcept{if(menu.owner!=std::thread::id{}&&menu.owner!=std::this_thread::get_id())std::terminate();menu=Menu{};}
std::vector<HomeMenuVertex> home_menu_geometry(){
    created();std::vector<HomeMenuVertex> result;if(!menu.active)return result;
    auto rectangle=[&](float x,float y,float width,float height,std::array<u8,3> color){
        for(auto point:std::array<std::array<float,2>,6>{{{x,y},{x+width,y},{x+width,y+height},{x,y},{x+width,y+height},{x,y+height}}})result.push_back({point[0],point[1],color[0],color[1],color[2],255});
    };
    auto text=[&](const char* value,float center_y){
        const float wide=galaxy::platform::wide_screen_width()==832?.75f:608.f/float(galaxy::platform::wide_screen_width());const float dx=menu.wide?.025f*wide:.025f;constexpr float dy=.035f;const auto length=std::strlen(value);const float start=-float(length*6-1)*dx*.5f;
        for(std::size_t n=0;n<length;++n){const auto rows=glyph(value[n]);for(unsigned row=0;row<7;++row)for(unsigned col=0;col<5;++col)if(rows[row]&(1u<<(4-col)))rectangle(start+float(n*6+col)*dx,center_y+(.5f*7-float(row+1))*dy,dx,dy,{240,244,250});}
    };
    rectangle(-1,-1,2,2,{20,24,32});text("PAUSED",.70f);
    constexpr const char* labels[]{"RESUME","RESTART","EXIT"};
    for(unsigned i=0;i<3;++i){const float y=.20f-float(i)*.35f;rectangle(-.72f,y-.13f,1.44f,.26f,i==menu.focus?std::array<u8,3>{42,92,168}:std::array<u8,3>{40,46,56});text(menu.confirming&&i==menu.focus?"CONFIRM":labels[i],y);}
    return result;
}
}
void RSO::HBMDraw(){
    const auto vertices=galaxy::platform::home_menu_geometry();if(vertices.empty())return;
    Mtx identity{{1,0,0,0},{0,1,0,0},{0,0,1,0}};
    Mtx44 projection{{1,0,0,0},{0,1,0,0},{0,0,-1,0},{0,0,0,1}};
    GXLoadPosMtxImm(identity,GX_PNMTX0);GXSetCurrentMtx(GX_PNMTX0);GXSetProjection(projection,GX_ORTHOGRAPHIC);
    GXSetViewport(0,0,640,456,0,1);GXSetScissor(0,0,640,456);GXSetScissorBoxOffset(0,0);
    GXClearVtxDesc();GXSetVtxAttrFmt(GX_VTXFMT4,GX_VA_POS,GX_POS_XY,GX_F32,0);GXSetVtxAttrFmt(GX_VTXFMT4,GX_VA_CLR0,GX_CLR_RGBA,GX_RGBA8,0);
    GXSetVtxDesc(GX_VA_POS,GX_DIRECT);GXSetVtxDesc(GX_VA_CLR0,GX_DIRECT);
    GXSetNumChans(1);GXSetNumTexGens(0);GXSetNumIndStages(0);GXSetNumTevStages(1);
    GXSetChanCtrl(GX_COLOR0A0,GX_DISABLE,GX_SRC_REG,GX_SRC_VTX,0,GX_DF_NONE,GX_AF_NONE);
    GXSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD_NULL,GX_TEXMAP_NULL,GX_COLOR0A0);GXSetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GXSetCullMode(GX_CULL_NONE);GXSetZMode(GX_FALSE,GX_ALWAYS,GX_FALSE);GXSetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GXSetBlendMode(GX_BM_NONE,GX_BL_ONE,GX_BL_ZERO,GX_LO_COPY);GXSetColorUpdate(GX_TRUE);
    GXSetFieldMask(GX_TRUE,GX_TRUE);GXSetFieldMode(GX_FALSE,GX_FALSE);GXSetDither(GX_FALSE);GXSetAlphaUpdate(GX_FALSE);
    const GXColor fog{0,0,0,0};GXSetFog(GX_FOG_NONE,0,1,0,1,fog);GXSetFogRangeAdj(GX_FALSE,0,nullptr);GXSetDstAlpha(GX_FALSE,0);
    GXBegin(GX_TRIANGLES,GX_VTXFMT4,static_cast<u16>(vertices.size()));
    for(const auto& v:vertices){GXPosition2f32(v.x,v.y);GXColor4u8(v.r,v.g,v.b,v.a);}GXEnd();
}
