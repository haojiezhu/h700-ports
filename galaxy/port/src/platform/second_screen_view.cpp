#include "platform/second_screen_view.hpp"
#include "assets/brfnt.hpp"
#include "assets/brlan.hpp"
#include "assets/brlyt.hpp"
#include "assets/bytes.hpp"
#include "assets/rarc.hpp"
#include "assets/tpl.hpp"
#include "assets/yaz0.hpp"
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace galaxy::platform::second_screen {
namespace {
using namespace galaxy::assets;
constexpr std::uint32_t kind_picture = 0x70696331, kind_text = 0x74787431;
constexpr std::uint32_t anim_pane = 0x524c5041, anim_colors = 0x524c5643;
// Panes outside these subtrees are the menu's buttons and letter. BG is the menu's striped dimming.
constexpr std::string_view drawn_roots[]{"BG", "PicStagebase", "Stars", "PicStagebase1", "Counter"};
constexpr const char* star_shadow_names[7]{"ShaStarA", "ShaStarB", "ShaStarC", "ShaStarD", "ShaStarE", "ShaStarF", "ShaStarG"};
constexpr const char* star_picture_names[7]{"PicStarA", "PicStarB", "PicStarC", "PicStarD", "PicStarE", "PicStarF", "PicStarG"};

Bytes read_archive(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw AssetError("cannot open " + path);
    std::vector<std::uint8_t> raw{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Bytes bytes(std::move(raw));
    if (bytes.size() >= 4 && bytes.be32(0) == 0x59617a30) return decompress_yaz0(bytes, 32u << 20);
    return bytes;
}

bool same_name(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

Bytes archive_file(const RarcArchive& archive, std::string_view name) {
    for (std::size_t i = 0; i < archive.entries().size(); ++i)
        if (!(archive.entries()[i].flags & 2) && same_name(archive.entry_name(i), name)) return archive.file(i);
    throw AssetError("missing " + std::string(name));
}

std::array<std::uint8_t, 4> rgba(unsigned r, unsigned g, unsigned b, unsigned a) {
    return {std::uint8_t(r), std::uint8_t(g), std::uint8_t(b), std::uint8_t(a)};
}

// GX tiled formats to RGBA8: I4, I8, IA4, IA8, RGB565, RGB5A3.
std::vector<std::uint8_t> decode(std::uint32_t format, unsigned width, unsigned height, ByteView data) {
    unsigned tile_w, tile_h, bits;
    switch (format) {
    case 0: tile_w = 8; tile_h = 8; bits = 4; break;
    case 1: tile_w = 8; tile_h = 4; bits = 8; break;
    case 2: tile_w = 8; tile_h = 4; bits = 8; break;
    case 3: tile_w = 4; tile_h = 4; bits = 16; break;
    case 4: case 5: tile_w = 4; tile_h = 4; bits = 16; break;
    default: throw AssetError("unsupported texture format " + std::to_string(format));
    }
    std::vector<std::uint8_t> out(std::size_t(width) * height * 4);
    std::size_t at = 0;
    for (unsigned ty = 0; ty < height; ty += tile_h)
        for (unsigned tx = 0; tx < width; tx += tile_w)
            for (unsigned y = 0; y < tile_h; ++y)
                for (unsigned x = 0; x < tile_w; ++x) {
                    std::array<std::uint8_t, 4> px{};
                    if (bits == 4) {
                        const auto byte = data.u8(at / 2);
                        const unsigned v = (at & 1) ? byte & 15 : byte >> 4;
                        px = rgba(v * 17, v * 17, v * 17, v * 17);
                    } else if (bits == 8) {
                        const auto v = data.u8(at);
                        if (format == 1) px = rgba(v, v, v, v);
                        else px = rgba((v & 15) * 17, (v & 15) * 17, (v & 15) * 17, (v >> 4) * 17);
                    } else {
                        const auto v = data.be16(at * 2);
                        if (format == 3) px = rgba(v & 255, v & 255, v & 255, v >> 8);
                        else if (format == 4)
                            px = rgba(((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31, 255);
                        else if (v & 0x8000)
                            px = rgba(((v >> 10) & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
                        else px = rgba(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 / 7);
                    }
                    ++at;
                    if (tx + x < width && ty + y < height)
                        std::copy(px.begin(), px.end(), out.begin() + (std::size_t(ty + y) * width + tx + x) * 4);
                }
    return out;
}

// GX CMPR (S3TC blocks in 8x8 tiles of four 4x4 blocks) to RGBA8.
std::vector<std::uint8_t> decode_cmpr(unsigned width, unsigned height, ByteView data) {
    std::vector<std::uint8_t> out(std::size_t(width) * height * 4);
    const auto colour = [](unsigned v) {
        return std::array<unsigned, 3>{((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31};
    };
    std::size_t at = 0;
    for (unsigned ty = 0; ty < height; ty += 8)
        for (unsigned tx = 0; tx < width; tx += 8)
            for (unsigned sub = 0; sub < 4; ++sub, at += 8) {
                const unsigned c0 = data.be16(at), c1 = data.be16(at + 2);
                const auto a = colour(c0), b = colour(c1);
                std::array<std::array<std::uint8_t, 4>, 4> palette{};
                for (unsigned k = 0; k < 3; ++k) {
                    palette[0][k] = std::uint8_t(a[k]);
                    palette[1][k] = std::uint8_t(b[k]);
                    palette[2][k] = std::uint8_t(c0 > c1 ? (2 * a[k] + b[k]) / 3 : (a[k] + b[k]) / 2);
                    palette[3][k] = std::uint8_t(c0 > c1 ? (a[k] + 2 * b[k]) / 3 : 0);
                }
                palette[0][3] = palette[1][3] = palette[2][3] = 255;
                palette[3][3] = c0 > c1 ? 255 : 0;
                const std::uint32_t bits = data.be32(at + 4);
                for (unsigned y = 0; y < 4; ++y)
                    for (unsigned x = 0; x < 4; ++x) {
                        const unsigned px = tx + (sub & 1) * 4 + x, py = ty + (sub >> 1) * 4 + y;
                        if (px >= width || py >= height) continue;
                        const auto& c = palette[(bits >> (30 - 2 * (y * 4 + x))) & 3];
                        std::copy(c.begin(), c.end(), out.begin() + (std::size_t(py) * width + px) * 4);
                    }
            }
    return out;
}

GLuint upload(std::uint32_t format, unsigned width, unsigned height, ByteView data) {
    const auto pixels = format == 14 ? decode_cmpr(width, height, data) : decode(format, width, height, data);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, GLsizei(width), GLsizei(height), 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

struct Font {
    Bytes file;
    BrfntView view;
    std::vector<GLuint> sheets;
    explicit Font(Bytes bytes) : file(std::move(bytes)), view(ByteView(file)) {
        const auto& g = view.glyphs;
        for (unsigned i = 0; i < g.sheet_count; ++i)
            sheets.push_back(upload(g.format, g.width, g.height, g.sheets.subview(std::size_t(i) * g.sheet_size, g.sheet_size)));
    }
    std::optional<std::uint16_t> glyph(std::uint16_t code) const {
        for (const auto& map : view.maps) {
            if (code < map.begin || code > map.end) continue;
            if (map.method == 0) return std::uint16_t(map.words[0] + code - map.begin);
            if (map.method == 1) {
                const auto index = map.words[code - map.begin];
                if (index != 0xffff) return index;
                continue;
            }
            for (std::size_t i = 1; i + 1 < map.words.size(); i += 2)
                if (map.words[i] == code) return map.words[i + 1];
        }
        return std::nullopt;
    }
    BrfntWidths widths(std::uint16_t index) const {
        for (const auto& range : view.widths)
            if (index >= range.begin && index <= range.end) return range.widths[index - range.begin];
        return view.default_widths;
    }
};

// 2D affine transform: x' = a x + c y + e, y' = b x + d y + f.
struct Affine {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Affine operator*(const Affine& o) const {
        return {a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.e + c * o.f + e,
                b * o.e + d * o.f + f};
    }
    std::array<float, 2> apply(float x, float y) const { return {a * x + c * y + e, b * x + d * y + f}; }
};

struct Node {
    std::array<float, 3> translate{}, rotate{};
    std::array<float, 2> scale{}, size{};
    std::array<std::uint32_t, 4> colors{};
    float alpha = 255;
    bool visible = true;
    std::vector<char16_t> text;
};

float hermite(const std::vector<LayoutHermiteKey>& keys, float frame) {
    if (frame <= keys.front().frame) return keys.front().value;
    if (frame >= keys.back().frame) return keys.back().value;
    for (std::size_t i = 0; i + 1 < keys.size(); ++i) {
        const auto& k0 = keys[i];
        const auto& k1 = keys[i + 1];
        if (frame < k0.frame || frame >= k1.frame) continue;
        if (frame == k0.frame || k1.frame == k0.frame) return k0.value;
        const float t1 = frame - k0.frame, t2 = 1 / (k1.frame - k0.frame);
        const float t1t1t2 = t1 * t1 * t2, t1t1t2t2 = t1t1t2 * t2, t1t1t1t2t2 = t1 * t1t1t2t2,
                    t1t1t1t2t2t2 = t1t1t1t2t2 * t2;
        return k0.value - (2 * t1t1t1t2t2t2 - 3 * t1t1t2t2) * (k0.value - k1.value) +
               (t1t1t1t2t2 - 2 * t1t1t2 + t1) * k0.slope + (t1t1t1t2t2 - t1t1t2) * k1.slope;
    }
    return keys.back().value;
}

void set_channel(std::uint32_t& color, unsigned channel, float value) {
    const unsigned shift = 24 - 8 * channel;
    const auto v = std::uint32_t(std::clamp(std::lround(value), 0l, 255l));
    color = (color & ~(0xffu << shift)) | (v << shift);
}

std::array<float, 4> unpack(std::uint32_t color) {
    return {float(color >> 24) / 255, float((color >> 16) & 255) / 255, float((color >> 8) & 255) / 255,
            float(color & 255) / 255};
}

std::array<float, 4> tev_color(const LayoutMaterial& material, unsigned index) {
    std::array<float, 4> out{};
    for (unsigned i = 0; i < 4; ++i) out[i] = std::clamp(float(material.tev_colors[index][i]) / 255, 0.f, 1.f);
    return out;
}

void number_text(std::vector<char16_t>& text, std::int32_t value) {
    const auto digits = std::to_string(value);
    text.assign(digits.begin(), digits.end());
}

void units_text(std::vector<char16_t>& text, const char16_t* units) {
    text.clear();
    for (std::size_t i = 0; units[i] != 0; ++i) text.push_back(units[i]);
}

constexpr const char* vertex_source = R"(#version 300 es
in vec2 position;
in vec2 coordinate;
in vec4 color;
uniform vec2 scale;
out vec2 v_coordinate;
out vec4 v_color;
void main() {
    gl_Position = vec4(position * scale, 0.0, 1.0);
    v_coordinate = coordinate;
    v_color = color;
}
)";
// NW4R's default material: the texture blends between the material's two TEV colours, times the
// vertex colour.
constexpr const char* fragment_source = R"(#version 300 es
precision mediump float;
in vec2 v_coordinate;
in vec4 v_color;
uniform sampler2D image;
uniform vec4 color0;
uniform vec4 color1;
out vec4 fragment;
void main() {
    fragment = mix(color0, color1, texture(image, v_coordinate)) * v_color;
}
)";

GLuint compile(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(shader, sizeof log, nullptr, log);
        throw AssetError(std::string("second screen shader: ") + log);
    }
    return shader;
}
}

// The textures of a J3D model's TEX1 block, in order.
std::vector<GLuint> model_textures(const Bytes& model) {
    const ByteView b(model);
    for (std::size_t at = 0x20; at + 8 <= b.size(); at += b.be32(at + 4)) {
        if (b.be32(at) != 0x54455831) {
            if (b.be32(at + 4) == 0) break;
            continue;
        }
        std::vector<GLuint> result;
        const unsigned count = b.be16(at + 8);
        const std::size_t headers = at + b.be32(at + 12);
        for (unsigned i = 0; i < count; ++i) {
            const std::size_t h = headers + i * 32;
            const unsigned width = b.be16(h + 2), height = b.be16(h + 4);
            const std::size_t image = h + b.be32(h + 0x1c);
            result.push_back(upload(b.u8(h), width, height, b.subview(image, b.size() - image)));
        }
        return result;
    }
    throw AssetError("model without textures");
}

struct View::Impl {
    Bytes layout_bytes, appear_bytes, star_bytes;
    // The star select's sky (ObjectData/ScenarioSelectSky): a star field and a nebula band.
    std::vector<GLuint> sky;
    Brlyt layout;
    Brlan appear, stars;
    std::vector<GLuint> textures;
    std::vector<Font> fonts;
    std::vector<Node> base;
    std::vector<bool> drawn;
    std::map<std::string, std::size_t, std::less<>> by_name;
    GLuint program = 0, buffer = 0, array = 0, white = 0;
    GLint scale_at = -1, color0_at = -1, color1_at = -1;
    std::vector<float> vertices;

    Impl(RarcArchive menu, RarcArchive font_archive, const RarcArchive& sky_archive)
        : layout_bytes(archive_file(menu, "pausemenu.brlyt")), appear_bytes(archive_file(menu, "appear.brlan")),
          star_bytes(archive_file(menu, "star.brlan")), layout(ByteView(layout_bytes)), appear(ByteView(appear_bytes)),
          stars(ByteView(star_bytes)) {
        for (const auto& name : layout.textures) {
            const Bytes file = archive_file(menu, name);
            const Tpl tpl{ByteView(file)};
            if (tpl.textures.empty()) throw AssetError("empty " + name);
            const auto& t = tpl.textures.front();
            textures.push_back(upload(t.format, t.width, t.height, t.image));
        }
        sky = model_textures(archive_file(sky_archive, "scenarioselectsky.bdl"));
        if (sky.size() < 2) throw AssetError("sky without its two textures");
        fonts.reserve(layout.fonts.size());
        for (const auto& name : layout.fonts) fonts.emplace_back(archive_file(font_archive, name));
        base.resize(layout.panes.size());
        drawn.resize(layout.panes.size());
        for (std::size_t i = 0; i < layout.panes.size(); ++i) {
            const auto& pane = layout.panes[i];
            auto& node = base[i];
            node.translate = pane.translate; node.rotate = pane.rotate; node.scale = pane.scale; node.size = pane.size;
            node.colors = pane.colors; node.alpha = pane.alpha; node.visible = (pane.flags & 1) != 0;
            node.text.assign(pane.text.begin(), pane.text.end());
            if (!node.text.empty() && node.text.back() == 0) node.text.pop_back();
            by_name.emplace(pane.name, i);
            const bool root = std::find(std::begin(drawn_roots), std::end(drawn_roots), pane.name) != std::end(drawn_roots);
            // The per-language scenario boxes duplicate ShaScenario and TxtScenario.
            const bool language = (pane.name.rfind("ShaScenario", 0) == 0 || pane.name.rfind("TxtScenario", 0) == 0) &&
                                  pane.name.size() > 11;
            drawn[i] = !language && (root || (pane.parent && drawn[*pane.parent]));
        }
        animate(base, appear, float(appear.frames));
        const GLuint vs = compile(GL_VERTEX_SHADER, vertex_source), fs = compile(GL_FRAGMENT_SHADER, fragment_source);
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glBindAttribLocation(program, 0, "position");
        glBindAttribLocation(program, 1, "coordinate");
        glBindAttribLocation(program, 2, "color");
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) throw AssetError("second screen program did not link");
        scale_at = glGetUniformLocation(program, "scale");
        color0_at = glGetUniformLocation(program, "color0");
        color1_at = glGetUniformLocation(program, "color1");
        glGenBuffers(1, &buffer);
        glGenVertexArrays(1, &array);
        glBindVertexArray(array);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), nullptr);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(4 * sizeof(float)));
        glBindVertexArray(0);
        const std::uint8_t one[4]{255, 255, 255, 255};
        glGenTextures(1, &white);
        glBindTexture(GL_TEXTURE_2D, white);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, one);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }

    void animate(std::vector<Node>& nodes, const Brlan& animation, float frame) const {
        for (const auto& content : animation.contents) {
            if (content.material) continue;
            const auto found = by_name.find(content.name);
            if (found == by_name.end()) continue;
            auto& node = nodes[found->second];
            for (const auto& info : content.infos)
                for (const auto& target : info.targets) {
                    if (target.hermite.empty()) continue;
                    const float v = hermite(target.hermite, frame);
                    if (info.kind == anim_pane) {
                        if (target.target < 3) node.translate[target.target] = v;
                        else if (target.target < 6) node.rotate[target.target - 3] = v;
                        else if (target.target < 8) node.scale[target.target - 6] = v;
                        else node.size[target.target - 8] = v;
                    } else if (info.kind == anim_colors) {
                        if (target.target == 16) node.alpha = std::clamp(v, 0.f, 255.f);
                        else set_channel(node.colors[target.target / 4], target.target % 4, v);
                    }
                }
        }
    }

    Node* node(std::vector<Node>& nodes, std::string_view name) {
        const auto found = by_name.find(name);
        return found == by_name.end() ? nullptr : &nodes[found->second];
    }

    Affine local(const Node& node) const {
        const float radians = node.rotate[2] * 3.14159265f / 180;
        const float cs = std::cos(radians), sn = std::sin(radians);
        return {cs * node.scale[0], sn * node.scale[0], -sn * node.scale[1], cs * node.scale[1], node.translate[0],
                node.translate[1]};
    }

    Affine global(const std::vector<Node>& nodes, std::size_t index) const {
        Affine m = local(nodes[index]);
        for (auto parent = layout.panes[index].parent; parent; parent = layout.panes[*parent].parent)
            m = local(nodes[*parent]) * m;
        return m;
    }

    // Follows PauseMenu::appear: the coin and Star Bit counters move left as their numbers grow.
    void place(std::vector<Node>& nodes, std::string_view pane, std::string_view anchor) {
        const auto moved = by_name.find(pane), target = by_name.find(anchor);
        if (moved == by_name.end() || target == by_name.end()) return;
        const auto at = global(nodes, target->second).apply(0, 0);
        Affine parent;
        if (const auto up = layout.panes[moved->second].parent) parent = global(nodes, *up);
        const float det = parent.a * parent.d - parent.b * parent.c;
        if (det == 0) return;
        const float x = at[0] - parent.e, y = at[1] - parent.f;
        nodes[moved->second].translate[0] = (parent.d * x - parent.c * y) / det;
        nodes[moved->second].translate[1] = (-parent.b * x + parent.a * y) / det;
    }

    void apply(std::vector<Node>& nodes, const Status& status) {
        const auto text = [&](std::string_view name, auto&& fill) {
            if (auto* n = node(nodes, name)) fill(n->text);
        };
        for (const char* prefix : {"Sha", "Txt"}) {
            const std::string p(prefix);
            text(p + "StageTitle", [&](auto& t) { units_text(t, status.title); });
            text(p + "Scenario", [&](auto& t) { units_text(t, status.scenario); });
            text(p + "Star", [&](auto& t) { units_text(t, status.star_label); });
            text(p + "Mario", [&](auto& t) { units_text(t, status.player_label); });
            text(p + "Coin", [&](auto& t) { units_text(t, status.coin_label); });
            text(p + "Piece", [&](auto& t) { units_text(t, status.piece_label); });
            text(p + "StarNum", [&](auto& t) { number_text(t, status.stars); });
            text(p + "MarioNum", [&](auto& t) { number_text(t, status.lives); });
            text(p + "CoinNum", [&](auto& t) { number_text(t, status.coins); });
            text(p + "PieceNum", [&](auto& t) { number_text(t, status.star_bits); });
        }
        if (auto* scenario = node(nodes, "ScenarioTitle")) scenario->visible = !status.hide_scenario;
        if (status.hide_scenario)
            // PauseMenu adds a screen-space (y-down) follow offset of 39.
            if (auto* title = node(nodes, "ShaStageTitle")) title->translate[1] -= 39;
        for (unsigned i = 0; i < 7; ++i) {
            if (auto* n = node(nodes, star_shadow_names[i])) n->visible = !status.hide_scenario && (status.star_shadows >> i & 1);
            if (auto* n = node(nodes, star_picture_names[i])) n->visible = (status.star_pictures >> i & 1) != 0;
        }
        if (!status.hide_scenario) animate(nodes, stars, status.star_frame);
        place(nodes, "Coin", status.coins >= 100 ? "CPosition3" : status.coins >= 10 ? "CPosition2" : "CPosition1");
        place(nodes, "Piece", status.star_bits >= 1000 ? "PPosition4" : status.star_bits >= 100 ? "PPosition3" :
                              status.star_bits >= 10 ? "PPosition2" : "PPosition1");
    }

    void quad(const Affine& m, const std::array<std::array<float, 2>, 4>& corners, const std::array<float, 8>& uv,
              const std::array<std::array<float, 4>, 4>& colors, GLuint texture, const std::array<float, 4>& c0,
              const std::array<float, 4>& c1) {
        vertices.clear();
        constexpr unsigned order[6]{0, 1, 2, 2, 1, 3};
        for (const unsigned k : order) {
            const auto p = m.apply(corners[k][0], corners[k][1]);
            vertices.insert(vertices.end(), {p[0], p[1], uv[k * 2], uv[k * 2 + 1], colors[k][0], colors[k][1],
                                             colors[k][2], colors[k][3]});
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform4fv(color0_at, 1, c0.data());
        glUniform4fv(color1_at, 1, c1.data());
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertices.size() * sizeof(float)), vertices.data(), GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    // The pane's rectangle in its own space, y up, placed by its base position.
    static std::array<std::array<float, 2>, 4> rectangle(const LayoutPane& pane, const Node& node, float& left, float& top) {
        left = -node.size[0] * float(pane.base_position % 3) / 2;
        top = node.size[1] * float(pane.base_position / 3) / 2;
        return {{{left, top}, {left + node.size[0], top}, {left, top - node.size[1]},
                 {left + node.size[0], top - node.size[1]}}};
    }

    static GLint wrap(std::uint8_t mode) {
        switch (mode & 3) {
        case 1: return GL_REPEAT;
        case 2: return GL_MIRRORED_REPEAT;
        default: return GL_CLAMP_TO_EDGE;
        }
    }

    void picture(const LayoutPane& pane, const Node& node, const Affine& m, float alpha) {
        const auto& material = layout.materials[pane.material];
        GLuint texture = white;
        std::array<float, 8> uv{0, 0, 1, 0, 0, 1, 1, 1};
        if (!pane.coordinates.empty()) uv = pane.coordinates.front();
        if (!material.textures.empty() && material.textures.front().index < textures.size()) {
            const auto& map = material.textures.front();
            texture = textures[map.index];
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(map.wrap_s_filter));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(map.wrap_t_filter));
            // Texture SRT: translate x y, rotate, scale x y, about the texture centre. No pane here rotates.
            if (!material.srts.empty()) {
                const auto& srt = material.srts.front();
                for (unsigned k = 0; k < 4; ++k) {
                    uv[k * 2] = (uv[k * 2] - 0.5f) * srt[3] + 0.5f + srt[0];
                    uv[k * 2 + 1] = (uv[k * 2 + 1] - 0.5f) * srt[4] + 0.5f + srt[1];
                }
            }
        }
        float left, top;
        const auto corners = rectangle(pane, node, left, top);
        std::array<std::array<float, 4>, 4> colors;
        for (unsigned i = 0; i < 4; ++i) { colors[i] = unpack(node.colors[i]); colors[i][3] *= alpha; }
        quad(m, corners, uv, colors, texture, tev_color(material, 0), tev_color(material, 1));
    }

    struct Glyph { const Font* font; std::uint16_t index; float advance; };

    void text(const LayoutPane& pane, const Node& node, const Affine& m, float alpha, bool luigi) {
        if (node.text.empty() || pane.font >= fonts.size()) return;
        const Font& font = fonts[pane.font];
        const Font* pictures = nullptr;
        for (std::size_t i = 0; i < layout.fonts.size(); ++i)
            if (same_name(layout.fonts[i], "PictureFont.brfnt")) pictures = &fonts[i];
        const float sx = pane.font_size[0] / float(font.view.width), sy = pane.font_size[1] / float(font.view.height);
        const float line_height = float(font.view.linefeed) * sy + pane.line_space;
        std::vector<std::vector<Glyph>> lines(1);
        for (std::size_t i = 0; i < node.text.size(); ++i) {
            const char16_t unit = node.text[i];
            if (unit == '\n') { lines.emplace_back(); continue; }
            const Font* source = &font;
            std::uint16_t code = unit;
            if (unit == 0x1a) {
                if (i + 2 >= node.text.size()) break;
                const unsigned length = (node.text[i + 1] >> 8) / 2, group = node.text[i + 1] & 255;
                const char16_t tag = node.text[i + 2];
                i += std::max(1u, length) - 1;
                if (group != 3 || !pictures) continue;
                source = pictures;
                code = std::uint16_t(tag + '0');
                // The player icon tag: Mario's or Luigi's face (ReplaceTagProcessor).
                if (code == 0x5b) code = luigi ? 'L' : 'B';
            }
            auto index = source->glyph(code);
            if (!index) index = source->glyph(source->view.alternate);
            if (!index) continue;
            lines.back().push_back({source, *index, float(source->widths(*index).advance) * sx});
        }
        std::vector<float> widths;
        float block_width = 0;
        for (const auto& line : lines) {
            float w = 0;
            for (std::size_t k = 0; k < line.size(); ++k) w += line[k].advance + (k ? pane.char_space : 0);
            widths.push_back(w);
            block_width = std::max(block_width, w);
        }
        const float block_height = pane.font_size[1] + float(lines.size() - 1) * line_height;
        float left, top;
        rectangle(pane, node, left, top);
        const float mag_h = float(pane.text_position % 3) / 2, mag_v = float(pane.text_position / 3) / 2;
        const float block_left = left + (node.size[0] - block_width) * mag_h;
        float line_top = top - (node.size[1] - block_height) * mag_v;
        const auto& material = layout.materials[pane.material];
        const auto c0 = tev_color(material, 0), c1 = tev_color(material, 1);
        auto top_color = unpack(node.colors[0]), bottom_color = unpack(node.colors[1]);
        top_color[3] *= alpha; bottom_color[3] *= alpha;
        for (std::size_t l = 0; l < lines.size(); ++l, line_top -= line_height) {
            const unsigned align = pane.text_alignment == 0 ? pane.text_position % 3 : pane.text_alignment - 1u;
            float x = block_left + (block_width - widths[l]) * float(align) / 2;
            for (std::size_t k = 0; k < lines[l].size(); ++k) {
                if (k) x += pane.char_space;
                const auto& glyph = lines[l][k];
                const auto& g = glyph.font->view.glyphs;
                const auto w = glyph.font->widths(glyph.index);
                const unsigned per_sheet = unsigned(g.columns) * g.rows;
                const unsigned sheet = glyph.index / per_sheet, cell = glyph.index % per_sheet;
                if (sheet >= glyph.font->sheets.size()) { x += glyph.advance; continue; }
                const float cell_x = float((cell % g.columns) * (g.cell_width + 1u) + 1),
                            cell_y = float((cell / g.columns) * (g.cell_height + 1u) + 1);
                const float u0 = cell_x / g.width, v0 = cell_y / g.height, u1 = (cell_x + w.glyph_width) / g.width,
                            v1 = (cell_y + g.cell_height) / g.height;
                const float gx = x + float(w.left) * sx, gw = float(w.glyph_width) * sx, gh = float(g.cell_height) * sy;
                const float gy = line_top - float(glyph.font->view.ascent - g.baseline) * sy;
                quad(m, {{{gx, gy}, {gx + gw, gy}, {gx, gy - gh}, {gx + gw, gy - gh}}}, {u0, v0, u1, v0, u0, v1, u1, v1},
                     {top_color, top_color, bottom_color, bottom_color}, glyph.font->sheets[sheet], c0, c1);
                x += glyph.advance;
            }
        }
    }

    // The sky in screen space: the model's base colour, the star field at one texel per pixel, the nebula
    // band across the middle.
    void draw_sky(unsigned width, unsigned height) {
        glUniform2f(scale_at, 1, 1);
        constexpr std::array<float, 4> one{1, 1, 1, 1}, none{0, 0, 0, 0}, base{4 / 255.f, 12 / 255.f, 16 / 255.f, 1};
        const std::array<std::array<float, 2>, 4> screen{{{-1, 1}, {1, 1}, {-1, -1}, {1, -1}}};
        glDisable(GL_BLEND);
        quad(Affine{}, screen, {0, 0, 1, 0, 0, 1, 1, 1}, {one, one, one, one}, white, base, base);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        const float u = float(width) / 256, v = float(height) / 256;
        for (const GLuint texture : sky) {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texture == sky[0] ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        }
        quad(Affine{}, screen, {0, 0, u, 0, 0, v, u, v}, {one, one, one, one}, sky[0], none, one);
        const std::array<float, 4> haze{1, 1, 1, 0.7f};
        quad(Affine{}, {{{-1, 0.55f}, {1, 0.55f}, {-1, -0.55f}, {1, -0.55f}}}, {0, 0, u, 0, 0, 1, u, 1},
             {haze, haze, haze, haze}, sky[1], none, one);
    }

    // The star select's missions as rows between the plates: the pause menu's star (gold when owned), then
    // the name in the scenario text's style. The mission being played is at full strength, the others dimmed.
    void draw_missions(const std::vector<Node>& nodes, const Status& status) {
        const auto sha_star = by_name.find("ShaStarA"), pic_star = by_name.find("PicStarA");
        const auto sha_text = by_name.find("ShaScenario"), txt_text = by_name.find("TxtScenario");
        if (sha_star == by_name.end() || pic_star == by_name.end() || sha_text == by_name.end() || txt_text == by_name.end())
            return;
        const unsigned count = std::min<unsigned>(status.missions, mission_slots);
        constexpr float top = 66, bottom = -112, text_left = -170, text_width = 440;
        const float step = std::min(30.f, (top - bottom) / float(std::max(count, 1u)));
        const float first = (top + bottom) / 2 + step * float(count - 1) / 2;
        const float scale = std::min(1.f, step / 30);
        for (unsigned row = 0; row < count; ++row) {
            const float y = first - step * float(row);
            const float alpha = row == status.mission_current ? 1 : 0.55f;
            const Affine star = local(Node{{-200, y, 0}, {}, {0.8f * scale, 0.8f * scale}});
            // The menu's empty star is a dark shadow that the sky hides; a faint gold star stands in.
            const bool owned = (status.mission_owned >> row & 1) != 0;
            if (owned) picture(layout.panes[sha_star->second], nodes[sha_star->second], star, 1);
            picture(layout.panes[pic_star->second], nodes[pic_star->second], star * local(nodes[pic_star->second]),
                    owned ? 1 : 0.3f);
            std::vector<char16_t> name;
            for (unsigned i = 0; i < name_units && status.mission_names[row][i]; ++i) name.push_back(status.mission_names[row][i]);
            if (row == status.mission_current && status.purple_coins >= 0) {
                const std::string coins = "  " + std::to_string(status.purple_coins) + "/100";
                name.insert(name.end(), coins.begin(), coins.end());
            }
            for (const auto found : {sha_text, txt_text}) {
                LayoutPane pane = layout.panes[found->second];
                pane.text_position = 3;
                pane.text_alignment = 0;
                pane.font_size = {pane.font_size[0] * scale, pane.font_size[1] * scale};
                Node node = nodes[found->second];
                node.text = name;
                node.size = {text_width, step};
                const float shadow = found == sha_text ? -2 : 0;
                node.translate = {text_left + text_width / 2, y + shadow, 0};
                text(pane, node, local(node), alpha, status.luigi);
            }
        }
    }

    void draw(unsigned width, unsigned height, const Status* status) {
        glViewport(0, 0, GLsizei(width), GLsizei(height));
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glUseProgram(program);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(glGetUniformLocation(program, "image"), 0);
        glBindVertexArray(array);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        draw_sky(width, height);
        if (!status) {
            glBindVertexArray(0);
            glUseProgram(0);
            glDisable(GL_BLEND);
            return;
        }
        std::vector<Node> nodes = base;
        apply(nodes, *status);
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        // The whole 608x456 layout, centred and as large as the screen allows.
        const float fit = std::min(float(width) / layout.size[0], float(height) / layout.size[1]);
        glUniform2f(scale_at, 2 * fit / float(width), 2 * fit / float(height));
        std::vector<Affine> world(nodes.size());
        std::vector<float> alphas(nodes.size(), 1);
        std::vector<bool> shown(nodes.size(), false);
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const auto& pane = layout.panes[i];
            const auto parent = pane.parent;
            shown[i] = nodes[i].visible && (!parent || shown[*parent]);
            world[i] = parent ? world[*parent] * local(nodes[i]) : local(nodes[i]);
            alphas[i] = nodes[i].alpha / 255;
            if (parent && (layout.panes[*parent].flags & 2)) alphas[i] *= alphas[*parent];
            if (!shown[i] || !drawn[i] || alphas[i] <= 0) continue;
            if (pane.kind == kind_picture) picture(pane, nodes[i], world[i], alphas[i]);
            else if (pane.kind == kind_text) text(pane, nodes[i], world[i], alphas[i], status->luigi);
        }
        if (!status->hide_scenario) draw_missions(nodes, *status);
        glBindVertexArray(0);
        glUseProgram(0);
        glDisable(GL_BLEND);
    }
};

View::View(std::string gamedata) : gamedata_(std::move(gamedata)) {}
View::~View() = default;

void View::draw(unsigned width, unsigned height, const Status* status) {
    if (failed_ || width == 0 || height == 0) return;
    try {
        if (!impl_) {
            const std::string folder = gamedata_ + "/files/LayoutData/";
            impl_ = std::make_unique<Impl>(RarcArchive(read_archive(folder + "PauseMenu.arc")),
                                           RarcArchive(read_archive(folder + "Font.arc")),
                                           RarcArchive(read_archive(gamedata_ + "/files/ObjectData/ScenarioSelectSky.arc")));
            std::printf("Second screen: pause menu status\n");
        }
        impl_->draw(width, height, status);
    } catch (const std::exception& error) {
        failed_ = true;
        impl_.reset();
        std::printf("Second screen: status off, %s\n", error.what());
    }
}
}
