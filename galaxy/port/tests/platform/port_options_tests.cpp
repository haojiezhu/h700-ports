#include "platform/port_options.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

namespace {
using namespace galaxy::platform;
void require(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "port options: %s\n", message); std::abort(); }
}
std::uint8_t bits(std::initializer_list<PadButton> buttons) {
    std::uint8_t value = 0;
    for (auto button : buttons) value |= std::uint8_t(1u << unsigned(button));
    return value;
}
std::string read(const std::string& path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), {}};
}
}

int main() {
    const auto standard = ControlMap::defaults();
    require(standard.buttons[unsigned(Action::jump)] == bits({PadButton::a, PadButton::r1}) &&
            standard.buttons[unsigned(Action::star_bit)] == bits({PadButton::b, PadButton::r2}) &&
            standard.buttons[unsigned(Action::spin)] == bits({PadButton::x}) &&
            standard.buttons[unsigned(Action::camera)] == bits({PadButton::y}) &&
            standard.buttons[unsigned(Action::crouch)] == bits({PadButton::l1}), "default controls");
    const auto swapped = ControlMap::defaults(true);
    require(swapped.buttons[unsigned(Action::jump)] == bits({PadButton::a, PadButton::r2}) &&
            swapped.buttons[unsigned(Action::star_bit)] == bits({PadButton::b, PadButton::r1}), "swap_r defaults");
    require(standard.first(Action::jump) == PadButton::a && standard.first(Action::crouch) == PadButton::l1, "first button");
    require(describe(standard) == "jump a r1, star_bit b r2, spin x, camera y, crouch l1", "description");

    DisplayChoice choice;
    require(parse_display("fill", choice) && choice.kind == DisplayChoice::Kind::fill, "fill");
    require(parse_display(" 3:2 ", choice) && choice.kind == DisplayChoice::Kind::ratio && choice.width == 3 &&
            choice.height == 2, "ratio");
    require(parse_display("AUTO", choice) && choice.kind == DisplayChoice::Kind::automatic, "auto");
    for (const char* bad : {"", "wide", "3:0", "0:2", "3:2:1", "3:2x", "-4:3", "3"})
        require(!parse_display(bad, choice) && choice.kind == DisplayChoice::Kind::automatic, "bad display values");

    char directory[] = "/tmp/galaxy-port-options-XXXXXX";
    require(mkdtemp(directory), "temporary directory");
    const std::string path = std::string(directory) + "/options.txt";

    // A missing file gets a template that changes nothing, and is read back the same.
    auto options = load_port_options(directory, false);
    require(options.controls == standard && options.display.kind == DisplayChoice::Kind::automatic, "missing file defaults");
    const auto written = read(path);
    require(written.find("#jump=a r1\n") != std::string::npos && written.find("#display=auto\n") != std::string::npos,
            "template lists the defaults");
    options = load_port_options(directory, false);
    require(options.controls == standard && read(path) == written, "template keeps the defaults and is not rewritten");
    require(load_port_options(directory, true).controls == swapped, "template keeps swap_r");

    {
        std::ofstream output(path, std::ios::trunc);
        output << "jump=b\r\n  star_bit = A, R2 \n# crouch=r1\ncamera=q\nspin=\nunknown=1\nno equals\ndisplay=fill\n";
    }
    options = load_port_options(directory, false);
    require(options.controls.buttons[unsigned(Action::jump)] == bits({PadButton::b}) &&
            options.controls.buttons[unsigned(Action::star_bit)] == bits({PadButton::a, PadButton::r2}),
            "edited controls");
    require(options.controls.buttons[unsigned(Action::crouch)] == standard.buttons[unsigned(Action::crouch)] &&
            options.controls.buttons[unsigned(Action::camera)] == standard.buttons[unsigned(Action::camera)] &&
            options.controls.buttons[unsigned(Action::spin)] == standard.buttons[unsigned(Action::spin)],
            "commented and unusable lines keep their defaults");
    require(options.display.kind == DisplayChoice::Kind::fill, "display line");

    require(load_port_options(nullptr, false).controls == standard, "no save directory");
    std::remove(path.c_str());
    rmdir(directory);
    std::puts("port options: defaults, template, edits, rejected lines and display values passed");
}
