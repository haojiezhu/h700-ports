#include "game/native_star_pointer.hpp"
#include <Game/Screen/StarPointerDirector.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>
namespace {
void require(bool condition, const char* why) { if (!condition) { std::fprintf(stderr,"pointer: %s\n",why);std::abort(); } }
bool near(float a,float b) { return std::fabs(a-b)<.001f; }
}
int main() {
    StarPointerTransformHolder transform;
    for(unsigned row=0;row<4;++row) for(unsigned column=0;column<4;++column) {
        require(transform.mProjMtx.mMtx[row][column]==(row==column?1.f:0.f),"actual constructor projection has four bounded identity rows");
        if(row<3) require(transform.mViewMtx.mMtx[row][column]==(row==column?1.f:0.f),"original view identity preserved");
    }
    const TVec2f position(320,228);
    const TVec2f directions[]={{1,0},{-1,0},{0,1},{0,-1},{1,1},{-1,-1}};
    const TVec2f expected[]={{660,228},{-20,228},{320,476},{320,-20},{568,476},{72,-20}};
    for(unsigned i=0;i<6;++i) {
        TVec2f output(-999,-999);
        require(galaxy::compat::move_pointer_to_screen_edge(output,position,directions[i],640,456,-20,-20),"edge intersection");
        require(near(output.x,expected[i].x)&&near(output.y,expected[i].y),"primary screen/margin geometry");
    }
    TVec2f unchanged(7,9);
    require(!galaxy::compat::move_pointer_to_screen_edge(unchanged,{680,228},{1,0},640,456,-20,-20)&&unchanged.x==7&&unchanged.y==9,"outside source unchanged");
    require(!galaxy::compat::move_pointer_to_screen_edge(unchanged,position,{0,0},640,456,0,0)&&unchanged.x==7&&unchanged.y==9,"stationary direction unchanged");
    TVec2f alias=position;
    require(galaxy::compat::move_pointer_to_screen_edge(alias,alias,{1,1},640,456,10,20)&&near(alias.x,528)&&near(alias.y,436),"in-place output and inset bounds");
    std::puts("native star pointer edge projection, expanded margins and aliasing passed");
}
