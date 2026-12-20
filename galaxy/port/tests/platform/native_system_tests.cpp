#include <revolution/sc.h>
#include <revolution/nand.h>
#include <cstring>
#include "platform/native_lifecycle.hpp"
#include "platform/native_system.hpp"
#include <Game/NWC24/NWC24System.hpp>
#include <revolution/os/OSCache.h>
#include <revolution/base/PPCArch.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <sys/stat.h>
namespace {
void require(bool value) { if (!value) std::abort(); }
unsigned resets = 0, powers = 0;
void reset() { ++resets; }
void power() { ++powers; }
}
int main() {
    require(SCGetLanguage()==SC_LANG_ENGLISH && SCGetAspectRatio()==SC_ASPECT_RATIO_4x3 &&
        SCGetSoundMode()==SC_SOUND_MODE_STEREO && SCGetProgressiveMode()==SC_PROGRESSIVE_MODE_ON &&
        SCGetEuRgb60Mode()==SC_EURGB60_MODE_OFF);
    require(galaxy::platform::wide_screen_width()==832);
    galaxy::platform::set_wide_screen_width(684); require(galaxy::platform::wide_screen_width()==684);
    for (int units : {608, 833}) {
        bool refused=false; try { galaxy::platform::set_wide_screen_width(units); } catch (const std::invalid_argument&) { refused=true; }
        require(refused && galaxy::platform::wide_screen_width()==684);
    }
    galaxy::platform::set_wide_screen_width(832);
    std::array<unsigned char,97> bytes{}; bytes[0]=19;bytes[96]=37;const auto expected=bytes;
    for (auto function : {DCFlushRange,DCStoreRange,DCStoreRangeNoSync,DCInvalidateRange}) {
        function(bytes.data()+1,95);function(nullptr,0);require(bytes==expected);
        bool rejected=false;try{function(nullptr,1);}catch(const std::invalid_argument&){rejected=true;}require(rejected);
        rejected=false;try{function(reinterpret_cast<void*>(UINTPTR_MAX-3),8);}catch(const std::invalid_argument&){rejected=true;}require(rejected);
    }
    NWC24System messaging(nullptr, 0);
    NWC24Err error = NWC24_OK; s32 detail = 0; u32 size = 99;
    require(!messaging.open(&error, &detail) && error == NWC24_ERR_DISABLED && detail == NWC24_ERR_DISABLED);
    require(!messaging.send(nullptr,nullptr,nullptr,0,nullptr,0));
    require(messaging.isSent(&error,&size) && error == NWC24_ERR_DISABLED && size == 0);
    require(!messaging.close(&error) && error == NWC24_ERR_LIB_NOT_OPENED);
    require(!messaging.open(nullptr,nullptr) && messaging.isSent(nullptr,nullptr));
    for (unsigned lifetime=0;lifetime<2;++lifetime) {
        using namespace galaxy::platform;
        start_native_lifecycle();require(!OSGetResetButtonState()&&!dispatch_native_power_event());
        require(!OSSetResetCallback(reset)&&!OSSetPowerCallback(power));
        set_native_reset_button(true);set_native_reset_button(true);require(OSGetResetButtonState()&&resets==lifetime+1);
        set_native_reset_button(false);require(!OSGetResetButtonState());require(dispatch_native_power_event()&&powers==lifetime+1);
        const ExitReason reasons[]{ExitReason::frontend,ExitReason::restart,ExitReason::reboot_request,ExitReason::power_request};
        for(unsigned action=0;action<4;++action){
            bool requested=false;
            try { switch(action){case 0:OSReturnToMenu();break;case 1:OSRestart(17);break;case 2:OSRebootSystem();break;case 3:OSShutdownSystem();break;} }
            catch(const ApplicationExit& exit){requested=exit.reason==reasons[action]&&exit.restart_flags==(action==1?17u:0u);}
            require(requested);
        }
        require(OSSetResetCallback(nullptr)==reset&&OSSetPowerCallback(nullptr)==power);
        stop_native_lifecycle();
    }
    NANDBanner banner;
    std::memset(&banner, 0xcc, sizeof(banner));
    const u16 title[]{u'M', u'a', u'r', u'i', u'o', 0x2605, 0}, empty[]{0};
    NANDInitBanner(&banner, NAND_BANNER_FLAG_NOTCOPY, title, empty);
    require(banner.signature == NAND_BANNER_SIGNATURE && banner.flag == NAND_BANNER_FLAG_NOTCOPY);
    require(!std::memcmp(banner.comment[0], title, sizeof(title)) && banner.comment[1][0] == u' ');
    require(banner.comment[0][31] == 0 && banner.comment[1][31] == 0 && banner.iconSpeed == 0);
    for (auto byte : banner.reserved) require(byte == 0);
    for (auto byte : banner.bannerTexture) require(byte == 0);
    for (const auto& icon : banner.iconTexture) for (auto byte : icon) require(byte == 0);
    std::array<u16, 32> full; full.fill(0x03a9);
    NANDInitBanner(&banner, 0, full.data(), full.data());
    for (const auto& row : banner.comment) for (auto unit : row) require(unit == 0x03a9);
    bool rejected = false;
    try { NANDInitBanner(nullptr, 0, title, empty); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected);
    {
        using namespace galaxy::platform;
        char directory[] = "/tmp/galaxy-settings-XXXXXX";
        require(mkdtemp(directory) != nullptr);
        const std::string path = std::string(directory) + "/settings.txt";
        const auto saved = [&] { std::ifstream input(path); std::stringstream text; text << input.rdbuf(); return text.str(); };
        require(star_bit_reach() == 1);
        load_settings(directory);
        require(star_bit_reach() == 1 && saved().empty());
        set_star_bit_reach(4);
        require(star_bit_reach() == 4 && saved() == "star_bit_reach=4\npointer_speed=3\nlanguage=0\n");
        set_star_bit_reach(9);
        require(star_bit_reach() == star_bit_reach_levels && saved() == "star_bit_reach=5\npointer_speed=3\nlanguage=0\n");
        set_star_bit_reach(1);
        { std::ofstream(path) << "star_bit_reach=0\nstar_bit_reach=3\nstar_bit_reach=6\n"; }
        load_settings(directory);
        require(star_bit_reach() == 3);
        { std::ofstream(path) << "language=1\nlanguage=7\n"; }
        load_settings(directory);
        require(language() == Language::spanish && SCGetLanguage() == SC_LANG_SPANISH);
        set_next_language(Language::french);
        require(language() == Language::spanish && next_language() == Language::french && saved() == "star_bit_reach=3\npointer_speed=3\nlanguage=2\n");
        { std::ofstream(path) << "swap_r=1\nswap_l=1\n"; }
        load_settings(directory);
        require(swap_right_buttons() && swap_left_buttons());
        set_next_language(Language::spanish);
        require(saved() == "star_bit_reach=3\npointer_speed=3\nlanguage=1\nswap_r=1\nswap_l=1\n");
        { std::ofstream(path) << "language=0\n"; }
        load_settings(directory);
        require(language() == Language::english && SCGetLanguage() == SC_LANG_ENGLISH);
        require(pointer_speed() == 3);
        set_pointer_speed(9);
        require(pointer_speed() == pointer_speed_levels && saved().find("pointer_speed=5\n") != std::string::npos);
        { std::ofstream(path) << "pointer_speed=0\npointer_speed=2\npointer_speed=6\n"; }
        load_settings(directory);
        require(pointer_speed() == 2);
        set_pointer_speed(3);

        const std::string gamedata = std::string(directory) + "/gamedata", files = gamedata + "/files";
        const auto folders = [&](std::initializer_list<const char*> names) {
            for (const char* name : {"UsEnglish", "UsSpanish", "UsFrench", "EuEnglish", "EuSpanish", "EuFrench", "EuGerman", "EuItalian"})
                rmdir((files + "/" + name).c_str());
            for (const char* name : names) mkdir((files + "/" + name).c_str(), 0755);
        };
        mkdir(gamedata.c_str(), 0755);
        mkdir(files.c_str(), 0755);
        find_languages(gamedata.c_str());
        require(!european_disc() && language_after(Language::french) == Language::english);

        folders({"EuEnglish", "EuSpanish", "EuFrench", "EuGerman", "EuItalian"});
        { std::ofstream(path) << "language=3\n"; }
        load_settings(directory);
        find_languages(gamedata.c_str());
        require(european_disc() && language() == Language::german && SCGetLanguage() == SC_LANG_GERMAN);
        require(std::string(language_folder()) == "EuGerman");
        require(language_after(Language::french) == Language::german && language_after(Language::italian) == Language::english);

        folders({"UsEnglish", "UsSpanish", "UsFrench"});
        load_settings(directory);
        find_languages(gamedata.c_str());
        require(!european_disc() && language() == Language::english && next_language() == Language::english);
        require(std::string(language_folder()) == "UsEnglish" && language_after(Language::french) == Language::english);

        folders({});
        rmdir(files.c_str());
        rmdir(gamedata.c_str());
        std::remove(path.c_str());
        rmdir(directory);
    }
    PPCSync();std::puts("native 4:3 system settings, saved port settings and coherent CPU cache spans passed");
}
