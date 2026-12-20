// Super Smash Bros. Brawl (RSBE01, revision 1) on gekko-recomp.
#include "gcrt/frontend.hpp"
#include <cstdlib>
int main(int argc, char** argv) {
    gcrt::GameInfo game{};
    game.title = "Super Smash Bros. Brawl";
    game.efb_height = 480;
    game.symbols = "symbols.txt";
    game.config = "brawl.cfg";
    game.dol_sha1 = "2a78a0b3f375bfc85c7e42e20bc8551d1492d5d8";
    game.disc_name = "Super Smash Bros. Brawl, USA, revision 1";
    game.controls = gcrt::Controls::gamecube_by_label;
    const char* rate = std::getenv("TEST_DRAW_RATE");
    game.draw_rate = rate ? unsigned(std::atoi(rate)) : 0;
    return gcrt::run_frontend(game, argc, argv);
}
