#include "platform/button_prompts.hpp"
#include "assets/bmg.hpp"
#include "compat/message_tags.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>

namespace galaxy::platform {
// Generated from src/platform/button_glyphs by cmake/EmbedFiles.cmake.
const unsigned char* button_glyph_file(const char* name, std::size_t& size);
}

namespace {
std::atomic<unsigned> prompt_sticks{2};
std::atomic<galaxy::platform::PadButton> prompt_jump{galaxy::platform::PadButton::a},
    prompt_star_bit{galaxy::platform::PadButton::b}, prompt_spin{galaxy::platform::PadButton::x},
    prompt_crouch{galaxy::platform::PadButton::l1};

struct Image {
    unsigned width, height, depth;
    const unsigned char* pixels;
};

// The embedded glyphs are 8-bit PAM images made by tools/make-button-glyphs.py.
Image image(const char* name) {
    std::size_t size = 0;
    const auto* data = galaxy::platform::button_glyph_file(name, size);
    const std::string header(reinterpret_cast<const char*>(data), data ? std::min<std::size_t>(size, 128) : 0);
    const auto end = header.find("ENDHDR\n");
    unsigned width = 0, height = 0, depth = 0, maxval = 0;
    if (end == std::string::npos ||
        std::sscanf(header.c_str(), "P7\nWIDTH %u\nHEIGHT %u\nDEPTH %u\nMAXVAL %u", &width, &height, &depth, &maxval) != 4 ||
        maxval != 255 || (depth != 2 && depth != 4) || size - end - 7 != std::size_t(width) * height * depth)
        throw std::logic_error(std::string("invalid embedded button glyph ") + name);
    return {width, height, depth, data + end + 7};
}

std::uint16_t be16(const unsigned char* p) { return std::uint16_t(p[0] << 8 | p[1]); }
std::uint32_t be32(const unsigned char* p) { return std::uint32_t(be16(p)) << 16 | be16(p + 2); }

unsigned scale(unsigned value, unsigned max) { return (value * max + 127) / 255; }

// GX RGB5A3: opaque texels keep five bits per channel, translucent ones three alpha bits and four per channel.
std::uint16_t rgb5a3(const unsigned char* rgba) {
    const unsigned alpha = scale(rgba[3], 7);
    if (alpha == 7)
        return std::uint16_t(0x8000 | scale(rgba[0], 31) << 10 | scale(rgba[1], 31) << 5 | scale(rgba[2], 31));
    if (alpha == 0) return 0;
    return std::uint16_t(alpha << 12 | scale(rgba[0], 15) << 8 | scale(rgba[1], 15) << 4 | scale(rgba[2], 15));
}

struct Font {
    unsigned char* bytes;
    std::size_t size;
    std::size_t glyphs = 0, cmaps[4] = {}, cmap_count = 0;

    bool section(std::size_t at, std::size_t bytes_needed) const { return at <= size && bytes_needed <= size - at; }

    // The glyph index ResFontBase maps the code to, or -1.
    long glyph(std::uint16_t code) const {
        for (std::size_t i = 0; i < cmap_count; ++i) {
            const auto* map = bytes + cmaps[i];
            const auto begin = be16(map + 8), end = be16(map + 10), method = be16(map + 12);
            if (code < begin || code > end) continue;
            if (method == 0) return be16(map + 20) + (code - begin);
            if (method == 1 && section(cmaps[i] + 20, 2u * (end - begin + 1u))) {
                const auto index = be16(map + 20 + 2 * (code - begin));
                return index == 0xffff ? -1 : long(index);
            }
            if (method == 2 && section(cmaps[i] + 20, 2)) {
                const auto count = be16(map + 20);
                for (unsigned k = 0; k < count && section(cmaps[i] + 22 + 4u * k, 4); ++k)
                    if (be16(map + 22 + 4 * k) == code) return be16(map + 24 + 4 * k);
            }
        }
        return -1;
    }
};

// Cells of the original RMGE01 picture font: 34x35 RGB5A3 cells, three by three on 128x128 sheets.
constexpr unsigned cell_width = 34, cell_height = 35, sheet_side = 128, cells_per_row = 3, sheet_cells = 9;

void draw_cell(unsigned char* sheet, unsigned cell, const Image& glyph) {
    const unsigned left = cell % cells_per_row * (cell_width + 1), top = cell / cells_per_row * (cell_height + 1);
    for (unsigned y = 0; y < cell_height; ++y)
        for (unsigned x = 0; x < cell_width; ++x) {
            const unsigned sx = left + x, sy = top + y;
            const auto texel = rgb5a3(glyph.pixels + 4 * (y * cell_width + x));
            unsigned char* out = sheet + ((sy / 4) * (sheet_side / 4) + sx / 4) * 32 + ((sy % 4) * 4 + sx % 4) * 2;
            out[0] = std::uint8_t(texel >> 8);
            out[1] = std::uint8_t(texel);
        }
}

bool picture_font(Font& font) {
    const auto* b = font.bytes;
    if (font.size < 16 || std::memcmp(b, "RFNT", 4) || be16(b + 4) != 0xfeff) return false;
    std::size_t at = be16(b + 12);
    for (unsigned count = be16(b + 14); count && font.section(at, 8); --count) {
        const auto length = be32(b + at + 4);
        if (length < 8 || !font.section(at, length)) return false;
        if (!std::memcmp(b + at, "TGLP", 4) && length >= 32) font.glyphs = at;
        if (!std::memcmp(b + at, "CMAP", 4) && length >= 22 && font.cmap_count < 4) font.cmaps[font.cmap_count++] = at;
        at += length;
    }
    if (!font.glyphs || !font.cmap_count) return false;
    const auto* t = b + font.glyphs;
    const auto sheets = be16(t + 16);
    return t[8] == cell_width && t[9] == cell_height && be32(t + 12) == sheet_side * sheet_side * 2 &&
           be16(t + 18) == 5 && be16(t + 20) == cells_per_row && be16(t + 22) == 3 && be16(t + 24) == sheet_side &&
           be16(t + 26) == sheet_side && font.section(be32(t + 28), std::size_t(sheets) * be32(t + 12));
}

void report(const char* what) {
    static std::atomic<bool> reported{false};
    if (!reported.exchange(true)) std::fprintf(stderr, "Button prompts: %s; the Wii buttons stay.\n", what);
}

void draw_ia4(unsigned char* texels, const Image& glyph) {
    for (unsigned y = 0; y < glyph.height; ++y)
        for (unsigned x = 0; x < glyph.width; ++x) {
            const auto* p = glyph.pixels + 2 * (y * glyph.width + x);
            const auto alpha = scale(p[1], 15);
            texels[((y / 4) * (glyph.width / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8] =
                std::uint8_t(alpha << 4 | (alpha ? scale(p[0], 15) : 0));
        }
}

using galaxy::text::tag_bytes;
constexpr PetariChar16 tag_start = 0x1a, picture_tag = 0x0603;
// Picture-font tag types are the glyph's code minus '0'.
enum : PetariChar16 { remote = 0x03, spin = 0x05, pointer = 0x06, stick = 0x0f, minus = 0x17, plus = 0x18 };

// The text read so far, without tags (colour tags often wrap a verb). Lower-case ASCII, line
// breaks as spaces, and a picture-font glyph as one non-letter.
struct Recent {
    static constexpr unsigned capacity = 16;
    PetariChar16 letters[capacity] = {};
    std::size_t positions[capacity] = {};
    unsigned count = 0;

    void push(PetariChar16 c, std::size_t at) {
        if (count == capacity) {
            std::copy(letters + 1, letters + capacity, letters);
            std::copy(positions + 1, positions + capacity, positions);
            --count;
        }
        letters[count] = c >= 'A' && c <= 'Z' ? PetariChar16(c + 32) : c == '\n' ? PetariChar16(' ') : c;
        positions[count++] = at;
    }
    // The text ends with this phrase, starting at a word boundary.
    bool ends(const char* phrase) const {
        const unsigned length = unsigned(std::strlen(phrase));
        if (length > count) return false;
        for (unsigned i = 0; i < length; ++i)
            if (letters[count - length + i] != PetariChar16(phrase[i])) return false;
        return length == count || letters[count - length - 1] < 'a' || letters[count - length - 1] > 'z';
    }
};

// "Shake [Remote]" becomes "Press [X]", the button that spins. The words are rewritten in place,
// so each pair has the same length and its spaces in the same places.
constexpr struct { const char* from; const char* to; } shake_phrases[] = {
    {"shake ", "press "}, {"agita ", "pulsa "}, {"agitas ", "pulsas "}, {"secoue la ", "presse le "},
    {"secouez la ", "pressez le "}, {"secouer la ", "presser le "}, {"secouant la ", "pressant le "},
};

PetariChar16 remote_control(PetariChar16* text, const Recent& recent) {
    for (const auto& phrase : shake_phrases) {
        if (!recent.ends(phrase.from)) continue;
        const unsigned length = unsigned(std::strlen(phrase.from));
        for (unsigned i = 0; i + 1 < length; ++i) {
            PetariChar16& letter = text[recent.positions[recent.count - length + i]];
            if (phrase.to[i] == ' ') continue;
            const bool capital = letter >= 'A' && letter <= 'Z';
            letter = PetariChar16(phrase.to[i] - (capital ? 32 : 0));
        }
        return spin;
    }
    for (const char* phrase : {"aim ", "aim your ", "point your ", "screen with ", "apunta con ", "apunta con tu ",
                               "pantalla con ", "pointe la ", "pointez ", "pointez la ", "pointer la ", "cran avec la "})
        if (recent.ends(phrase)) return pointer;
    // Patch 0189 steers the game's tilt controls with the stick.
    for (const char* phrase : {"tilt ", "twist ", "hold ", "hold your ", "up your ", "up on ", "inclina ", "gira ", "sujeta ",
                               "incline la ", "inclinant la ", "tiens la ", "prends la "})
        if (recent.ends(phrase)) return stick;
    return remote;
}

// The units of a leading "[-] or [+]" up to the plus button's tag, or zero.
std::size_t minus_or_plus(const PetariChar16* text, std::size_t units) {
    static const PetariChar16 minus_tag[] = {tag_start, picture_tag, minus}, plus_tag[] = {tag_start, picture_tag, plus};
    if (units < 3 || !std::equal(minus_tag, minus_tag + 3, text)) return 0;
    for (const std::u16string_view word : {u" or ", u" o ", u" ou "})
        if (units >= 6 + word.size() && std::equal(word.begin(), word.end(), text + 3) &&
            std::equal(plus_tag, plus_tag + 3, text + 3 + word.size())) return 3 + word.size();
    return 0;
}

void adapt(PetariChar16* text, std::size_t units) {
    Recent recent;
    for (std::size_t i = 0; i < units;) {
        if (text[i] != tag_start) {
            recent.push(text[i], i);
            ++i;
            continue;
        }
        // "[-] or [+]" keeps only the plus button.
        const std::size_t removed = minus_or_plus(text + i, units - i);
        if (removed) {
            std::memmove(text + i, text + i + removed, (units + 1 - i - removed) * sizeof(PetariChar16));
            std::fill(text + units + 1 - removed, text + units + 1, PetariChar16(0));
            units -= removed;
            continue;
        }
        if (text[i + 1] == picture_tag) {
            if (text[i + 2] == remote) text[i + 2] = remote_control(text, recent);
            recent.push('#', i);
        }
        i += tag_bytes(text + i + 1) / 2;
    }
}

// Message text with '#x' as a picture-font tag of type x - '0' and '^n' as colour n.
std::u16string encode(std::u16string_view text) {
    std::u16string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        if (c == u'#') out += {tag_start, picture_tag, PetariChar16(text[++i] - u'0')};
        else if (c == u'^') out += {tag_start, 0x08ff, 0, PetariChar16((text[++i] - u'0') << 8)};
        else out += PetariChar16(c);
    }
    return out;
}

// The tilt lessons open by holding the Remote still in its basic position. With the stick, that
// position is the stick at rest, and patch 0189 passes the step without any input.
constexpr struct {
    const char* identifier;
    const char16_t* original;
    const char16_t* adapted;
} basic_positions[] = {
    {"Common_SurfingTutorial001", u"Point your #3 at the screen.", u"Let go of #?."},
    {"Common_SurfingTutorial001", u"Apunta con #3 a la pantalla.", u"Suelta #?."},
    {"Common_SurfingTutorial001", u"Pointe la #3 sur l'\u00e9cran.", u"L\u00e2che #?."},
    {"Common_TamakoroTutorial004", u"All right, you're on! Now, ^1hold #3\nstraight up^0.", u"All right, you're on!\nNow, ^1let go of #?^0."},
    {"Common_TamakoroTutorial004", u"\u00a1Muy bien, ya est\u00e1s encima! Ahora,\n^1sujeta #3 en posici\u00f3n vertical^0.",
     u"\u00a1Muy bien, ya est\u00e1s encima!\nAhora, ^1suelta #?^0."},
    {"Common_TamakoroTutorial004", u"Bon, c'est fait! Ensuite, ^1tiens la^0 #3 \n^1verticalement^0.", u"Bon, c'est fait!\nEnsuite, ^1l\u00e2che #?^0."},
};

void adapt_basic_position(galaxy::assets::BmgFile& messages, const char* identifier, const char16_t* original, const char16_t* adapted) {
    const int index = messages.find(identifier);
    if (index < 0) return;
    const auto from = encode(original), to = encode(adapted);
    messages.edit_text(std::size_t(index), [&](PetariChar16* text, std::size_t units) {
        if (units != from.size() || !std::equal(from.begin(), from.end(), text)) return;
        std::copy(to.begin(), to.end(), text);
        std::fill(text + to.size(), text + units, PetariChar16(0));
    });
}
} // namespace

void galaxy::platform::set_prompt_sticks(unsigned sticks) { prompt_sticks.store(sticks, std::memory_order_relaxed); }

void galaxy::platform::set_prompt_controls(const ControlMap& controls) {
    prompt_jump.store(controls.first(Action::jump), std::memory_order_relaxed);
    prompt_star_bit.store(controls.first(Action::star_bit), std::memory_order_relaxed);
    prompt_spin.store(controls.first(Action::spin), std::memory_order_relaxed);
    prompt_crouch.store(controls.first(Action::crouch), std::memory_order_relaxed);
}

void galaxy::platform::draw_button_glyphs(void* resource, std::size_t size) {
    Font font{static_cast<unsigned char*>(resource), size};
    if (!resource || !picture_font(font)) return report("the picture font has an unexpected shape");
    const unsigned sticks = prompt_sticks.load(std::memory_order_relaxed);
    const auto glyph_of = [](const std::atomic<PadButton>& button) { return pad_button_name(button.load(std::memory_order_relaxed)); };
    const struct { std::uint16_t code; const char* glyph; } glyphs[] = {
        {'0', glyph_of(prompt_jump)}, {'1', glyph_of(prompt_star_bit)}, {'5', glyph_of(prompt_spin)},
        {'6', sticks >= 2 ? "stick_r" : "dpad"}, {'?', sticks >= 1 ? "stick_l" : "dpad"}, {'C', "dpad"},
        {'H', "start"}, {'I', glyph_of(prompt_crouch)}};
    const auto* t = font.bytes + font.glyphs;
    const unsigned cells = sheet_cells * be16(t + 16);
    for (const auto& entry : glyphs) {
        const long index = font.glyph(entry.code);
        if (index < 0 || unsigned(index) >= cells) {
            report("the picture font lacks a button glyph");
            continue;
        }
        const auto glyph = image(entry.glyph);
        if (glyph.width != cell_width || glyph.height != cell_height || glyph.depth != 4)
            throw std::logic_error("embedded button glyph does not fit the picture font");
        draw_cell(font.bytes + be32(t + 28) + (index / sheet_cells) * be32(t + 12), index % sheet_cells, glyph);
    }
}

void galaxy::platform::draw_button_texture(const char* name, void* resource, std::size_t size) {
    const char* size_suffix = !name ? nullptr : !std::strcmp(name, "myiconabutton00.tpl") ? "_48"
                                              : !std::strcmp(name, "myiconabutton01.tpl") ? "_40" : nullptr;
    if (!size_suffix || !resource) return;
    const auto glyph = std::string("talk_") + pad_button_name(prompt_jump.load(std::memory_order_relaxed)) + size_suffix;
    auto* b = static_cast<unsigned char*>(resource);
    const auto icon = image(glyph.c_str());
    if (size < 12 || be32(b) != 0x0020af30 || be32(b + 4) != 1 || be32(b + 8) > size - 8) return;
    const auto header = be32(b + be32(b + 8));
    if (header > size - 12 || be16(b + header) != icon.height || be16(b + header + 2) != icon.width ||
        be32(b + header + 4) != 2 || icon.depth != 2)
        return report("the talk icon has an unexpected shape");
    const auto texels = be32(b + header + 8);
    if (texels > size || std::size_t(icon.width) * icon.height > size - texels)
        return report("the talk icon has an unexpected shape");
    draw_ia4(b + texels, icon);
}

void galaxy::platform::adapt_button_prompts(assets::BmgFile& messages) {
    for (const auto& line : basic_positions) adapt_basic_position(messages, line.identifier, line.original, line.adapted);
    for (std::size_t i = 0; i < messages.messages().size(); ++i) messages.edit_text(i, adapt);
}
