#include "assets/bmg.hpp"
#include "platform/button_prompts.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using galaxy::assets::BmgFile;
using galaxy::assets::Bytes;

#define check(value) ((value) ? void() : (std::fprintf(stderr, "check failed on line %d\n", __LINE__), std::abort()))

namespace {
void put16(std::vector<std::uint8_t>& out, std::size_t at, unsigned value) {
    out.at(at) = std::uint8_t(value >> 8);
    out.at(at + 1) = std::uint8_t(value);
}
void put32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    put16(out, at, value >> 16);
    put16(out, at + 2, value);
}
unsigned get16(const std::vector<std::uint8_t>& in, std::size_t at) { return unsigned(in.at(at)) << 8 | in.at(at + 1); }
std::uint32_t hash(const char* s) {
    std::uint32_t v = 0;
    while (*s) v = v * 31 + std::uint8_t(*s++);
    return v;
}

// One-message BMG and MessageId table in the shape BmgFile admits.
std::vector<std::uint8_t> ids(const char* name) {
    std::vector<std::uint8_t> b(48 + std::strlen(name) + 1);
    put32(b, 0, 1);
    put32(b, 4, 2);
    put32(b, 8, 40);
    put32(b, 12, 8);
    put32(b, 16, hash("MessageId"));
    put32(b, 20, 0xffffffff);
    b[27] = 6;
    put32(b, 28, hash("Index"));
    put32(b, 32, 0xffffffff);
    put16(b, 36, 4);
    std::memcpy(b.data() + 48, name, std::strlen(name) + 1);
    return b;
}
std::vector<std::uint8_t> message(const std::vector<PetariChar16>& text) {
    const auto dat_size = (8 + (text.size() + 2) * 2 + 31) / 32 * 32;
    std::vector<std::uint8_t> b(64 + dat_size);
    std::memcpy(b.data(), "MESGbmg1", 8);
    put32(b, 8, 64 + dat_size);
    put32(b, 12, 2);
    b[16] = 2;
    std::memcpy(b.data() + 32, "INF1", 4);
    put32(b, 36, 32);
    put16(b, 40, 1);
    put16(b, 42, 12);
    put32(b, 48, 2);
    std::memcpy(b.data() + 64, "DAT1", 4);
    put32(b, 68, dat_size);
    for (std::size_t i = 0; i < text.size(); ++i) put16(b, 74 + i * 2, text[i]);
    return b;
}

std::vector<PetariChar16> words(const char* text) {
    std::vector<PetariChar16> out;
    for (const char* c = text; *c; ++c) {
        // '#x' is a picture-font tag of type x - '0', '^n' colour n.
        if (*c == '#' && c[1]) {
            out.insert(out.end(), {0x1a, 0x0603, PetariChar16(*++c - '0')});
            continue;
        }
        if (*c == '^' && c[1]) {
            out.insert(out.end(), {0x1a, 0x08ff, 0, PetariChar16((*++c - '0') << 8)});
            continue;
        }
        out.push_back(PetariChar16(*c));
    }
    return out;
}

std::vector<PetariChar16> adapted(const char* text, const char* name = "Entry") {
    BmgFile file{Bytes(message(words(text))), Bytes(ids(name))};
    galaxy::platform::adapt_button_prompts(file);
    const auto* text_words = file.text(0);
    const std::vector<PetariChar16> out(text_words, text_words + file.messages()[0].units);
    check(text_words[out.size()] == 0);
    return out;
}

void messages() {
    check(adapted("Shake #3 to spin!") == words("Press #5 to spin!"));
    check(adapted("Step in and shake #3!") == words("Step in and press #5!"));
    check(adapted("Point your #3 at the screen.") == words("Point your #6 at the screen."));
    check(adapted("Point at the screen with #3.") == words("Point at the screen with #6."));
    check(adapted("Aim your #3, then #0.") == words("Aim your #6, then #0."));
    check(adapted("Tilt #3 to turn! Hold up your #3!") == words("Tilt #? to turn! Hold up your #?!"));
    check(adapted("Connect #4 to Player 1's #3.") == words("Connect #4 to Player 1's #3."));
    check(adapted("Communications with #3 stopped.") == words("Communications with #3 stopped."));
    check(adapted("Unshake #3.") == words("Unshake #3."));
    check(adapted("Press #G or #H to pause. #G alone.") == words("Press #H to pause. #G alone."));
    check(adapted("Point your #3 at the screen.", "Common_SurfingTutorial001") == words("Let go of #?."));
    check(adapted("All right, you're on! Now, ^1hold #3\nstraight up^0.", "Common_TamakoroTutorial004") ==
          words("All right, you're on!\nNow, ^1let go of #?^0."));
    check(adapted("Point your #3 at it.", "Common_SurfingTutorial001") == words("Point your #6 at it."));
    check(adapted("Agita #3") == words("Pulsa #5"));
    check(adapted("Si agitas #3,") == words("Si pulsas #5,"));
    check(adapted("^1Secoue ^0la^1 ^0#3") == words("^1Presse ^0le^1 ^0#5"));
    check(adapted("en ^1secouant^0 ^1la^0 #3.") == words("en ^1pressant^0 ^1le^0 #5."));
    check(adapted("Apunta con tu #3,") == words("Apunta con tu #6,"));
    check(adapted("Pointez l'\xe9" "cran avec la #3.") == words("Pointez l'\xe9" "cran avec la #6."));
    check(adapted("^1Inclina ^0#3") == words("^1Inclina ^0#?"));
    check(adapted("^1Incline^0 la #3") == words("^1Incline^0 la #?"));
    check(adapted("La connexion avec la #3") == words("La connexion avec la #3"));
    check(adapted("Oprime #G o #H") == words("Oprime #H"));
    check(adapted("Appuie sur #G ou #H") == words("Appuie sur #H"));
}

// A picture font shaped like RMGE01's: six 128x128 RGB5A3 sheets of 34x35 cells, codes
// 0x20, 0x30-0x5a and 0x61-0x66 mapped by table.
constexpr std::size_t sheets_at = 96, sheet_bytes = 128 * 128 * 2, cmap_at = sheets_at + 6 * sheet_bytes;
std::vector<std::uint8_t> font(unsigned format = 5) {
    std::vector<std::uint8_t> b(cmap_at + 164);
    std::memcpy(b.data(), "RFNT", 4);
    put16(b, 4, 0xfeff);
    put16(b, 6, 0x0104);
    put32(b, 8, std::uint32_t(b.size()));
    put16(b, 12, 16);
    put16(b, 14, 3);
    std::memcpy(b.data() + 16, "FINF", 4);
    put32(b, 20, 32);
    std::memcpy(b.data() + 48, "TGLP", 4);
    put32(b, 52, std::uint32_t(cmap_at - 48));
    b[56] = 34;
    b[57] = 35;
    put32(b, 60, sheet_bytes);
    put16(b, 64, 6);
    put16(b, 66, format);
    put16(b, 68, 3);
    put16(b, 70, 3);
    put16(b, 72, 128);
    put16(b, 74, 128);
    put32(b, 76, sheets_at);
    for (std::size_t i = sheets_at; i < cmap_at; ++i) b[i] = std::uint8_t(i * 7);
    std::memcpy(b.data() + cmap_at, "CMAP", 4);
    put32(b, cmap_at + 4, 164);
    put16(b, cmap_at + 8, 0x20);
    put16(b, cmap_at + 10, 0x66);
    put16(b, cmap_at + 12, 1);
    for (unsigned code = 0x20; code <= 0x66; ++code) {
        const unsigned glyph = code == 0x20 ? 0 : code >= 0x30 && code <= 0x5a ? code - 0x2f : code >= 0x61 ? code - 0x61 + 44 : 0xffff;
        put16(b, cmap_at + 20 + 2 * (code - 0x20), glyph);
    }
    return b;
}

// Texels of a glyph's cell, read back from the tiled sheet.
std::vector<unsigned> cell(const std::vector<std::uint8_t>& b, unsigned code) {
    const unsigned glyph = code - 0x2f, slot = glyph % 9, left = slot % 3 * 35, top = slot / 3 * 36;
    const std::size_t sheet = sheets_at + glyph / 9 * sheet_bytes;
    std::vector<unsigned> out;
    for (unsigned y = top; y < top + 35; ++y)
        for (unsigned x = left; x < left + 34; ++x)
            out.push_back(get16(b, sheet + ((y / 4) * 32 + x / 4) * 32 + ((y % 4) * 4 + x % 4) * 2));
    return out;
}

void glyphs() {
    const auto original = font();
    for (unsigned sticks : {0u, 1u, 2u}) {
        galaxy::platform::set_prompt_sticks(sticks);
        auto b = original;
        galaxy::platform::draw_button_glyphs(b.data(), b.size());
        for (unsigned code : {'0', '1', '5', '6', '?', 'C', 'H', 'I'}) check(cell(b, code) != cell(original, code));
        for (unsigned code : {'2', '3', '4', '7', 'F', 'G', 'J'}) check(cell(b, code) == cell(original, code));
        check(cell(b, '0') != cell(b, '1') && cell(b, 'C') != cell(b, 'H'));
        check((cell(b, '6') == cell(b, 'C')) == (sticks < 2));
        check((cell(b, '?') == cell(b, 'C')) == (sticks < 1));
        // The one-texel gaps between cells and everything outside the sheets stay.
        for (std::size_t i = 0; i < sheets_at; ++i) check(b[i] == original[i]);
        for (std::size_t i = cmap_at; i < b.size(); ++i) check(b[i] == original[i]);
        auto again = b;
        galaxy::platform::draw_button_glyphs(again.data(), again.size());
        check(again == b);
    }
    galaxy::platform::set_prompt_sticks(2);
    // Moved controls show their first button: jump on B and R1, Star Bits on A, crouch on R2.
    auto moved = galaxy::platform::ControlMap::defaults();
    moved.buttons[unsigned(galaxy::platform::Action::jump)] = 1u << 1 | 1u << 5;
    moved.buttons[unsigned(galaxy::platform::Action::star_bit)] = 1u << 0;
    moved.buttons[unsigned(galaxy::platform::Action::crouch)] = 1u << 7;
    auto standard = original;
    galaxy::platform::draw_button_glyphs(standard.data(), standard.size());
    galaxy::platform::set_prompt_controls(moved);
    auto remapped = original;
    galaxy::platform::draw_button_glyphs(remapped.data(), remapped.size());
    check(cell(remapped, '0') == cell(standard, '1') && cell(remapped, '1') == cell(standard, '0'));
    check(cell(remapped, '5') == cell(standard, '5') && cell(remapped, 'I') != cell(standard, 'I') &&
          cell(remapped, 'I') != cell(original, 'I'));
    galaxy::platform::set_prompt_controls(galaxy::platform::ControlMap::defaults());
    auto other = font(4);
    const auto unchanged = other;
    galaxy::platform::draw_button_glyphs(other.data(), other.size());
    check(other == unchanged);
    auto truncated = font();
    truncated.resize(cmap_at + 100);
    const auto truncated_copy = truncated;
    galaxy::platform::draw_button_glyphs(truncated.data(), truncated.size());
    check(truncated == truncated_copy);
}

std::vector<std::uint8_t> tpl(unsigned side, unsigned format = 2) {
    std::vector<std::uint8_t> b(64 + side * side, 0x5a);
    put32(b, 0, 0x0020af30);
    put32(b, 4, 1);
    put32(b, 8, 12);
    put32(b, 12, 20);
    put32(b, 16, 0);
    put16(b, 20, side);
    put16(b, 22, side);
    put32(b, 24, format);
    put32(b, 28, 64);
    return b;
}

void textures() {
    for (const auto& [name, side] : {std::pair{"myiconabutton00.tpl", 48u}, std::pair{"myiconabutton01.tpl", 40u}}) {
        auto b = tpl(side);
        const auto original = b;
        galaxy::platform::draw_button_texture(name, b.data(), b.size());
        check(b != original && std::equal(b.begin(), b.begin() + 64, original.begin()));
        auto wrong = tpl(side == 48 ? 40 : 48);
        const auto wrong_copy = wrong;
        galaxy::platform::draw_button_texture(name, wrong.data(), wrong.size());
        check(wrong == wrong_copy);
        auto rgba = tpl(side, 6);
        const auto rgba_copy = rgba;
        galaxy::platform::draw_button_texture(name, rgba.data(), rgba.size());
        check(rgba == rgba_copy);
    }
    auto other = tpl(48);
    const auto other_copy = other;
    galaxy::platform::draw_button_texture("myabuttonplate.tpl", other.data(), other.size());
    check(other == other_copy);
    // The talk icon shows the jump button.
    auto standard = tpl(48);
    galaxy::platform::draw_button_texture("myiconabutton00.tpl", standard.data(), standard.size());
    for (unsigned button = 1; button < galaxy::platform::pad_button_count; ++button) {
        auto moved = galaxy::platform::ControlMap::defaults();
        moved.buttons[unsigned(galaxy::platform::Action::jump)] = std::uint8_t(1u << button);
        galaxy::platform::set_prompt_controls(moved);
        for (unsigned side : {48u, 40u}) {
            auto b = tpl(side);
            const auto original = b;
            galaxy::platform::draw_button_texture(side == 48 ? "myiconabutton00.tpl" : "myiconabutton01.tpl", b.data(), b.size());
            check(b != original);
            if (side == 48) check(b != standard);
        }
    }
    galaxy::platform::set_prompt_controls(galaxy::platform::ControlMap::defaults());
}

std::vector<std::uint8_t> read(const char* path) {
    std::ifstream in(path, std::ios::binary);
    check(bool(in));
    return {std::istreambuf_iterator<char>(in), {}};
}

// With an original message.bmg and messageid.tbl, prints each message whose prompts changed.
void corpus(const char* bmg, const char* table) {
    const auto b = read(bmg), t = read(table);
    BmgFile original{Bytes(b), Bytes(t)}, file{Bytes(b), Bytes(t)};
    galaxy::platform::adapt_button_prompts(file);
    const char* names[0x20] = {"A", "B", "C", "Remote", "Nunchuk", "X", "Pointer"};
    names[0x0f] = "Stick";
    names[0x17] = "Minus";
    names[0x18] = "Start";
    for (std::size_t i = 0; i < file.messages().size(); ++i) {
        std::string before, after;
        for (auto* out : {&before, &after}) {
            const auto* text = (out == &before ? original : file).text(i);
            for (std::size_t k = 0; text[k];) {
                if (text[k] == 0x1a) {
                    const auto type = text[k + 2];
                    if ((text[k + 1] & 0xff) == 3) *out += std::string("[") + (type < 0x20 && names[type] ? names[type] : "?") + "]";
                    k += (text[k + 1] >> 8) / 2;
                    continue;
                }
                *out += text[k] < 0x80 ? char(text[k]) : '~';
                ++k;
            }
        }
        if (before != after) std::printf("%zu: %s\n", i, after.c_str());
    }
}
} // namespace

int main(int argc, char** argv) {
    messages();
    glyphs();
    textures();
    if (argc == 3) corpus(argv[1], argv[2]);
}
