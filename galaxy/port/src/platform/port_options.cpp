#include "platform/port_options.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>

namespace galaxy::platform {
namespace {
constexpr const char* button_names[pad_button_count]{"a", "b", "x", "y", "l1", "r1", "l2", "r2"};
constexpr const char* action_names[action_count]{"jump", "star_bit", "spin", "camera", "crouch"};

constexpr const char* options_template =
    "# Super Mario Galaxy options. To change one, remove the # in front of its\n"
    "# line, edit it and restart the game. Each line shows the default.\n"
    "\n"
    "# Buttons for each control: a, b, x, y, l1, r1, l2 or r2, several separated by\n"
    "# spaces. L2 and R2 also work with the D-pad, so a control on them acts while\n"
    "# the D-pad is released, and on R2 once the right stick has been used.\n"
    "#jump=a r1\n"
    "#star_bit=b r2\n"
    "#spin=x\n"
    "#camera=y\n"
    "#crouch=l1\n"
    "\n"
    "# The picture's shape: auto, fill or a shape such as 3:2. auto picks 16:9 on\n"
    "# wide screens and 4:3 on the others. fill fits the game's widescreen mode to\n"
    "# the screen: the view widens and menus keep their shape.\n"
    "#display=auto\n";

std::string trimmed(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

bool parse_buttons(const std::string& value, std::uint8_t& buttons) {
    std::uint8_t found = 0;
    std::size_t at = 0;
    while (true) {
        at = value.find_first_not_of(" \t,", at);
        if (at == std::string::npos) break;
        const auto end = std::min(value.find_first_of(" \t,", at), value.size());
        const auto name = value.substr(at, end - at);
        const auto known = std::find_if(std::begin(button_names), std::end(button_names),
                                        [&](const char* button) { return name == button; });
        if (known == std::end(button_names)) return false;
        found |= std::uint8_t(1u << (known - std::begin(button_names)));
        at = end;
    }
    if (!found) return false;
    buttons = found;
    return true;
}

void write_template(const std::string& path) {
    std::ofstream output(path, std::ios::trunc);
    output << options_template;
    if (!output.flush()) std::printf("Options: could not write %s\n", path.c_str());
}
}

const char* pad_button_name(PadButton button) { return button_names[unsigned(button)]; }
const char* action_name(Action action) { return action_names[unsigned(action)]; }

ControlMap ControlMap::defaults(bool swap_right) {
    constexpr auto bit = [](PadButton button) { return std::uint8_t(1u << unsigned(button)); };
    ControlMap map;
    map.buttons[unsigned(Action::jump)] = bit(PadButton::a) | bit(swap_right ? PadButton::r2 : PadButton::r1);
    map.buttons[unsigned(Action::star_bit)] = bit(PadButton::b) | bit(swap_right ? PadButton::r1 : PadButton::r2);
    map.buttons[unsigned(Action::spin)] = bit(PadButton::x);
    map.buttons[unsigned(Action::camera)] = bit(PadButton::y);
    map.buttons[unsigned(Action::crouch)] = bit(PadButton::l1);
    return map;
}

PadButton ControlMap::first(Action action) const {
    for (unsigned button = 0; button < pad_button_count; ++button)
        if (uses(action, PadButton(button))) return PadButton(button);
    return PadButton::a;
}

bool parse_display(const std::string& value, DisplayChoice& choice) {
    const auto text = lower(trimmed(value));
    if (text == "auto" || text == "fill") {
        choice = {text == "auto" ? DisplayChoice::Kind::automatic : DisplayChoice::Kind::fill, 0, 0};
        return true;
    }
    int width = 0, height = 0;
    char rest = 0;
    if (std::sscanf(text.c_str(), "%d:%d%c", &width, &height, &rest) != 2 || width < 1 || height < 1 ||
        width > 10000 || height > 10000)
        return false;
    choice = {DisplayChoice::Kind::ratio, width, height};
    return true;
}

PortOptions load_port_options(const char* directory, bool swap_right) {
    PortOptions options{ControlMap::defaults(swap_right), {}};
    if (!directory) return options;
    const auto path = std::string(directory) + "/options.txt";
    std::ifstream input(path);
    if (!input) {
        write_template(path);
        return options;
    }
    unsigned number = 0;
    for (std::string line; std::getline(input, line);) {
        ++number;
        const auto text = trimmed(line);
        if (text.empty() || text[0] == '#') continue;
        const auto equals = text.find('=');
        const auto key = lower(trimmed(text.substr(0, equals)));
        const auto value = equals == std::string::npos ? std::string() : lower(trimmed(text.substr(equals + 1)));
        bool used = false;
        if (key == "display") used = parse_display(value, options.display);
        for (unsigned action = 0; action < action_count; ++action)
            if (key == action_names[action]) used = parse_buttons(value, options.controls.buttons[action]);
        if (!used) std::printf("Options: line %u of options.txt ignored: %s\n", number, text.c_str());
    }
    return options;
}

std::string describe(const ControlMap& controls) {
    std::string text;
    for (unsigned action = 0; action < action_count; ++action) {
        if (action) text += ", ";
        text += action_names[action];
        for (unsigned button = 0; button < pad_button_count; ++button)
            if (controls.uses(Action(action), PadButton(button))) text += std::string(" ") + button_names[button];
    }
    return text;
}
}
