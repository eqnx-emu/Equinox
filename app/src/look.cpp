//
//  look.cpp
//  Equinox
//

#include "look.hpp"

#include "Settings.hpp"
#include "emu/Console.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include <borealis/extern/nanovg/stb_truetype.h>
#pragma GCC diagnostic pop

using namespace brls;
using namespace brls::literals;

namespace look {

namespace {

std::string room = "pc";
int fontTitle = 0, fontTitleThin = 0, fontText = 0, fontBold = 0;

NVGcolor hex(unsigned rgb) { return nvgRGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

struct Palette {
    const char* room;
    unsigned wall, letters, floor, ink;
};
constexpr Palette kPalettes[] = {
    {"pc", 0xd63a22, 0xe04e36, 0xb02c17, 0xffffff},
    {"switch", 0x3fd6a3, 0x5cdfb3, 0x22b584, 0x00261a},
    {"hosts", 0xff9d42, 0xffad60, 0xe58125, 0x2d1100},
    {"emulators", 0x7a2e8e, 0x8a3d9e, 0x5f206f, 0xffffff},
    {"ports", 0xb6d94c, 0xc3e163, 0x9cc033, 0x1c2600},
    {"snes", 0x4350d6, 0x525fe2, 0x323db3, 0xffffff},
    {"gba", 0xffc22b, 0xffcd50, 0xeba80c, 0x2a1a00},
    {"gbc", 0xff7aa8, 0xff8cb5, 0xee5f92, 0x33061a},
    {"ps1", 0x0b7f63, 0x17906f, 0x06634c, 0xffffff},
    {"home", 0xf4f0e6, 0xe6e0d0, 0xd9d1bd, 0x1d1a14},
    {"downloads", 0x1cb0cc, 0x38bdd6, 0x1192ab, 0x00212a},
    {"settings", 0xb9a5f3, 0xc7b7f7, 0x9d87e2, 0x1b0e44},
};

// The names on the walls are up to 800 px tall, too big for the glyph atlas:
// they are drawn as shapes.
class WallLetters {
  public:
    WallLetters() {
        std::ifstream in(std::string(BRLS_RESOURCES) + "ui_font/big_shoulders_900.ttf", std::ios::binary);
        file.assign(std::istreambuf_iterator<char>(in), {});
        ready = !file.empty() && stbtt_InitFont(&font, file.data(), 0);
    }

    // 0 when it has a letter that the font lacks.
    float width(const std::string& text, float size) const {
        if (!ready)
            return 0;
        const std::vector<int> s = letters(text);
        float sum = 0;
        for (size_t i = 0; i < s.size(); i++) {
            if (stbtt_FindGlyphIndex(&font, s[i]) == 0)
                return 0;
            sum += advance(s, i);
        }
        return sum * stbtt_ScaleForMappingEmToPixels(&font, size);
    }

    // Set the fill colour first.
    void fill(NVGcontext* vg, const std::string& text, float x, float y, float size) const {
        if (!ready)
            return;
        const std::vector<int> s = letters(text);
        const float k = stbtt_ScaleForMappingEmToPixels(&font, size);
        for (size_t i = 0; i < s.size(); i++) {
            const std::vector<stbtt_vertex>& shape = outline(s[i]);
            nvgBeginPath(vg);
            float area = 0, px = 0, py = 0;
            auto endContour = [&] {
                // TrueType: outlines clockwise (y up), holes the other way.
                if (area != 0)
                    nvgPathWinding(vg, area < 0 ? NVG_SOLID : NVG_HOLE);
                area = 0;
            };
            for (const stbtt_vertex& v : shape) {
                if (v.type == STBTT_vmove) {
                    endContour();
                    nvgMoveTo(vg, x + v.x * k, y - v.y * k);
                } else {
                    area += px * v.y - v.x * py;
                    if (v.type == STBTT_vline)
                        nvgLineTo(vg, x + v.x * k, y - v.y * k);
                    else
                        nvgQuadTo(vg, x + v.cx * k, y - v.cy * k, x + v.x * k, y - v.y * k);
                }
                px = v.x;
                py = v.y;
            }
            endContour();
            nvgFill(vg);
            x += advance(s, i) * k;
        }
    }

  private:
    std::vector<uint8_t> file;
    stbtt_fontinfo font{};
    bool ready = false;
    mutable std::map<int, std::vector<stbtt_vertex>> outlines;

    static std::vector<int> letters(const std::string& s) {
        std::vector<int> out;
        for (unsigned char c : s) {
            if ((c & 0xC0) == 0x80 && !out.empty())
                out.back() = out.back() << 6 | (c & 0x3F);
            else
                out.push_back(c < 0x80 ? c : c < 0xE0 ? c & 0x1F : c < 0xF0 ? c & 0x0F : c & 0x07);
        }
        return out;
    }

    float advance(const std::vector<int>& s, size_t i) const {
        int width = 0, bearing = 0;
        stbtt_GetCodepointHMetrics(&font, s[i], &width, &bearing);
        return width + (i + 1 < s.size() ? stbtt_GetCodepointKernAdvance(&font, s[i], s[i + 1]) : 0);
    }

    const std::vector<stbtt_vertex>& outline(int c) const {
        const auto found = outlines.find(c);
        if (found != outlines.end())
            return found->second;
        stbtt_vertex* v = nullptr;
        const int count = stbtt_GetCodepointShape(&font, c, &v);
        std::vector<stbtt_vertex>& shape = outlines[c];
        shape.assign(v, v + count);
        stbtt_FreeShape(&font, v);
        return shape;
    }
};

const WallLetters& wallLetters() {
    static const WallLetters letters;
    return letters;
}

// "Configurações" in capitals.
std::string capitals(std::string s) {
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = s[i], before = i > 0 ? s[i - 1] : 0;
        if (c < 0x80)
            s[i] = (char)std::toupper(c);
        else if (before == 0xC3 && c >= 0xA0 && c != 0xB7 && c != 0xBF)
            s[i] = (char)(c - 0x20); // à to þ
    }
    return s;
}

} // namespace

Colors colorsOf(const std::string& id) {
    const Palette* found = &kPalettes[0];
    for (const Palette& palette : kPalettes)
        if (id == palette.room)
            found = &palette;
    Colors colors{hex(found->wall), hex(found->letters), hex(found->floor), hex(found->ink)};
    if (Settings::instance().dark_rooms()) {
        const NVGcolor night = nvgRGB(10, 9, 16);
        colors.wall = nvgLerpRGBA(colors.wall, night, 0.72f);
        colors.letters = nvgLerpRGBA(colors.letters, night, 0.62f);
        colors.floor = nvgLerpRGBA(colors.floor, night, 0.80f);
        colors.ink = nvgRGB(245, 243, 250);
    }
    return colors;
}

void enter(const std::string& id) {
    room = id;
    const Colors c = colorsOf(id);
    const NVGcolor muted = fade(c.ink, 0.78f), faint = fade(c.ink, 0.5f), line = fade(c.ink, 0.22f);
    // Text at 4.5:1 or more on every wall: secondary text in solid ink, and
    // under white ink the focus darkens the wall (the lighter letters colour
    // left it at 4:1 in the PC and PS1 rooms).
    const bool whiteInk = c.ink.r + c.ink.g + c.ink.b > 1.5f;
    const NVGcolor focus = whiteInk ? nvgRGBf(c.wall.r * 0.75f, c.wall.g * 0.75f, c.wall.b * 0.75f) : c.letters;
    const std::pair<const char*, NVGcolor> values[] = {
        {"brls/background", c.wall},
        {"brls/text", c.ink},
        {"brls/text_disabled", faint},
        {"brls/backdrop", nvgRGBA(8, 7, 14, 200)},
        {"brls/accent", c.ink},
        {"brls/click_pulse", fade(c.ink, 0.15f)},
        {"brls/highlight/background", focus},
        {"brls/highlight/color1", c.ink},
        {"brls/highlight/color2", c.ink},
        {"brls/applet_frame/separator", nvgRGBA(0, 0, 0, 0)},
        {"brls/sidebar/background", c.floor},
        {"brls/sidebar/active_item", c.ink},
        {"brls/sidebar/separator", line},
        {"brls/header/border", line},
        {"brls/header/rectangle", c.ink},
        {"brls/header/subtitle", c.ink},
        {"brls/button/primary_enabled_background", c.ink},
        {"brls/button/primary_disabled_background", faint},
        {"brls/button/primary_enabled_text", c.wall},
        {"brls/button/primary_disabled_text", c.wall},
        {"brls/button/default_enabled_background", c.floor},
        {"brls/button/default_disabled_background", c.floor},
        {"brls/button/default_enabled_text", c.ink},
        {"brls/button/default_disabled_text", faint},
        {"brls/button/highlight_enabled_text", c.ink},
        {"brls/button/highlight_disabled_text", faint},
        {"brls/button/enabled_border_color", c.ink},
        {"brls/button/disabled_border_color", faint},
        {"brls/list/listItem_value_color", c.ink},
        {"brls/slider/pointer_color", c.ink},
        {"brls/slider/pointer_border_color", c.wall},
        {"brls/slider/line_filled", c.ink},
        {"brls/slider/line_empty", line},
        {"brls/spinner/bar_color", muted},
        {"equinox/card_inner", c.floor},
    };
    for (Theme* theme : {&Theme::getLightTheme(), &Theme::getDarkTheme()})
        for (const auto& [name, color] : values)
            theme->addColor(name, color);
}

const std::string& current() { return room; }

std::string wallName(const std::string& id) {
    if (const emu::Console* console = emu::findConsole(id))
        return console->shortName;
    return capitals(id == "home"        ? "Home"
                    : id == "pc"        ? "PC"
                    : id == "switch"    ? "Switch"
                    : id == "hosts"     ? "hosts/title"_i18n
                    : id == "emulators" ? "emu/title"_i18n
                    : id == "ports"     ? "ports/title"_i18n
                    : id == "downloads" ? "downloads/title"_i18n
                                        : "home/settings"_i18n);
}

void loadFonts() {
    NVGcontext* vg = Application::getNVGContext();
    std::vector<int> fallbacks;
    const std::string folder = BRLS_RESOURCES;
    // Onest first: it has the accents and alphabets the two new fonts lack.
    if (Application::loadFontFromFile("equinox/onest", folder + "font/onest_semibold.ttf"))
        fallbacks.push_back(Application::getFont("equinox/onest"));
    for (const std::string& name :
         {FONT_REGULAR, FONT_CHINESE_SIMPLIFIED, FONT_CHINESE_SIMPLIFIED_EXT, FONT_CHINESE_TRADITIONAL,
          FONT_KOREAN_REGULAR, FONT_SWITCH_ICONS, FONT_MATERIAL_ICONS, FONT_EMOJI}) {
        const int id = Application::getFont(name);
        if (id != FONT_INVALID && std::find(fallbacks.begin(), fallbacks.end(), id) == fallbacks.end())
            fallbacks.push_back(id);
    }
    auto load = [&](const std::string& name, const char* file) {
        if (!Application::loadFontFromFile(name, folder + "ui_font/" + file)) {
            Logger::warning("Could not load the font {}", file);
            return Application::getFont(FONT_REGULAR);
        }
        const int id = Application::getFont(name);
        for (int fallback : fallbacks)
            nvgAddFallbackFontId(vg, id, fallback);
        return id;
    };
    fontTitle = load("equinox/title", "big_shoulders_900.ttf");
    fontTitleThin = load("equinox/title_thin", "big_shoulders_700.ttf");
    fontBold = load("equinox/bold", "hanken_grotesk_700.ttf");
    // Last: it takes the name the fallbacks and every label read.
    fontText = load(FONT_REGULAR, "hanken_grotesk_600.ttf");
}

int titleFont() { return fontTitle; }
int titleThinFont() { return fontTitleThin; }
int textFont() { return fontText; }
int boldFont() { return fontBold; }

NVGcolor fade(NVGcolor color, float alpha) {
    color.a *= std::clamp(alpha, 0.0f, 1.0f);
    return color;
}
float mix(float a, float b, float k) { return a + (b - a) * k; }
float easeOut(float x) { return 1 - std::pow(1 - std::clamp(x, 0.0f, 1.0f), 4.0f); }

void spring(float& x, float& speed, float target, float stiffness, float dt) {
    if (Settings::instance().reduce_motion()) {
        x = target;
        speed = 0;
        return;
    }
    const int steps = std::max(1, (int)std::ceil(dt / 0.01f));
    const float d = dt / steps;
    for (int i = 0; i < steps; i++) {
        speed += (stiffness * (target - x) - 2 * std::sqrt(stiffness) * speed) * d;
        x += speed * d;
    }
}

void rect(NVGcontext* vg, float x, float y, float w, float h, NVGcolor color) {
    nvgBeginPath(vg);
    nvgRect(vg, x, y, w, h);
    nvgFillColor(vg, color);
    nvgFill(vg);
}

void picture(NVGcontext* vg, int texture, float tw, float th, float x, float y, float w, float h, float alpha) {
    const float k = std::max(w / tw, h / th), iw = tw * k, ih = th * k;
    nvgBeginPath(vg);
    nvgRect(vg, x, y, w, h);
    nvgFillPaint(vg, nvgImagePattern(vg, x + (w - iw) / 2, y + (h - ih) / 2, iw, ih, 0, texture, alpha));
    nvgFill(vg);
}

float text(NVGcontext* vg, const std::string& s, float x, float y, float size, int font,
           NVGcolor color, int align, float raster) {
    if (raster <= 0)
        raster = size;
    nvgSave(vg);
    nvgTranslate(vg, x, y);
    if (raster != size) {
        nvgTextScaleSnap(vg, 10.0f);
        nvgScale(vg, size / raster, size / raster);
    }
    nvgFontFaceId(vg, font);
    nvgFontSize(vg, raster);
    nvgTextAlign(vg, align | NVG_ALIGN_BASELINE);
    nvgFillColor(vg, color);
    if (color.a > 0.004f)
        nvgText(vg, 0, 0, s.c_str(), nullptr);
    const float width = nvgTextBounds(vg, 0, 0, s.c_str(), nullptr, nullptr);
    nvgRestore(vg);
    return width * size / raster;
}

float measure(NVGcontext* vg, const std::string& s, float size, int font) {
    nvgFontFaceId(vg, font);
    nvgFontSize(vg, size);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
    return nvgTextBounds(vg, 0, 0, s.c_str(), nullptr, nullptr);
}

std::string elided(NVGcontext* vg, const std::string& s, float size, int font, float width) {
    if (measure(vg, s, size, font) <= width)
        return s;
    const float room = width - measure(vg, "…", size, font);
    std::vector<NVGglyphPosition> glyphs(s.size() + 1);
    const int count = nvgTextGlyphPositions(vg, 0, 0, s.c_str(), nullptr, glyphs.data(), (int)glyphs.size());
    const char* end = s.c_str();
    for (int i = 0; i < count && glyphs[i].maxx <= room; i++)
        end = i + 1 < count ? glyphs[i + 1].str : s.c_str() + s.size();
    std::string cut(s.c_str(), end);
    while (!cut.empty() && cut.back() == ' ')
        cut.pop_back();
    return cut + "…";
}

std::vector<std::string> wrapped(NVGcontext* vg, const std::string& s, float size, int font,
                                 float width, size_t lines) {
    nvgFontFaceId(vg, font);
    nvgFontSize(vg, size);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
    std::vector<std::string> out;
    const char* at = s.c_str();
    NVGtextRow row;
    while (out.size() < lines && nvgTextBreakLines(vg, at, nullptr, width, &row, 1) > 0) {
        if (out.size() + 1 == lines && *row.next) {
            std::string rest(row.start, s.c_str() + s.size());
            std::replace(rest.begin(), rest.end(), '\n', ' ');
            out.push_back(elided(vg, rest, size, font, width));
            break;
        }
        out.emplace_back(row.start, row.end);
        at = row.next;
        while (*at == ' ')
            at++;
    }
    return out;
}

void shape(NVGcontext* vg, const std::string& s, float x, float y, float size, NVGcolor color) {
    nvgFillColor(vg, color);
    wallLetters().fill(vg, s, x - wallLetters().width(s, size) / 2, y, size);
}

void drawRoom(NVGcontext* vg, const std::string& id, float x, float y, float shift) {
    const Colors c = colorsOf(id);
    rect(vg, x, y, kWidth + 1, kHeight, c.wall);
    const std::string name = wallName(id);
    // Home has the games instead.
    if (const float at100 = id == "home" ? 0 : wallLetters().width(name, 100); at100 > 0) {
        const float size = std::min(820.0f, 115000 / at100);
        nvgSave(vg);
        nvgIntersectScissor(vg, x, y, kWidth, kFloor);
        nvgFillColor(vg, c.letters);
        wallLetters().fill(vg, name, x + kWidth / 2 - at100 * size / 200 + shift, y + 330 + size * 0.36f, size);
        nvgRestore(vg);
    }
    rect(vg, x, y + kFloor, kWidth + 1, kHeight - kFloor, c.floor);
}

} // namespace look
