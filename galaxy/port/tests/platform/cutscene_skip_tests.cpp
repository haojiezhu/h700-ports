#include "platform/cutscene_skip.hpp"
#include <cstdio>
#include <cstdlib>

namespace {
void require(bool value, const char* what) {
    if (!value) { std::fprintf(stderr, "cutscene skip: %s\n", what); std::abort(); }
}
// Frames that start at once over count frames, each of which ran a cutscene when cutscene is set.
unsigned fast_frames(unsigned count, bool cutscene) {
    unsigned fast = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (cutscene) galaxy::platform::note_cutscene_frame();
        fast += galaxy::platform::plan_fast_forward_frame();
    }
    return fast;
}
}

int main() {
    using namespace galaxy::platform;
    require(!cutscene_skip_held() && fast_frames(8, true) == 0, "a cutscene plays normally without the button");
    set_cutscene_skip_held(true);
    require(fast_frames(8, false) == 0, "the button alone changes nothing outside cutscenes");
    require(fast_frames(cutscene_speed * 5, true) == (cutscene_speed - 1) * 5,
        "a held button runs cutscene_speed logic frames per retrace");
    note_cutscene_frame();
    require(plan_fast_forward_frame(), "a cutscene frame plans the next frame to start at once");
    require(!plan_fast_forward_frame(), "a cutscene that ended stops fast-forwarding at once");
    note_cutscene_frame();
    set_cutscene_skip_held(false);
    require(!plan_fast_forward_frame(), "letting go stops fast-forwarding at once");
    require(!plan_fast_forward_frame(), "a frame's cutscene note is used once");
    return 0;
}
