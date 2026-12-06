//
//  name_strips.cpp
//  Equinox
//

#include "name_strips.hpp"
#include "Settings.hpp"
#include "look.hpp"

#include <algorithm>
#include <cmath>

namespace strips {
namespace {
constexpr float kLetterSize = 278, kLetterBase = 450;

struct Strip {
    const char* room;
    const char* letter;
};
constexpr Strip kStrips[kCount] = {{"pc", "E"},        {"hosts", "Q"}, {"gba", "U"},     {"ps1", "I"},
                                   {"downloads", "N"}, {"snes", "O"},  {"settings", "X"}};
} // namespace

float progress(float t, float from, float length) {
    return std::clamp((t - from) / length, 0.0f, 1.0f);
}

float ease(float k, float x1, float y1, float x2, float y2) {
    float low = 0, high = 1, s = 0.5f;
    auto at = [&s](float a, float b) { return 3 * s * (1 - s) * ((1 - s) * a + s * b) + s * s * s; };
    for (int i = 0; i < 14; i++) {
        (at(x1, x2) < k ? low : high) = s;
        s = (low + high) / 2;
    }
    return k >= 1 ? 1 : at(y1, y2);
}
float slowing(float k) { return ease(k, 0.16f, 1, 0.3f, 1); }
float leaving(float k) { return ease(k, 0.7f, 0, 0.2f, 1); }

NVGcolor backdrop() { return nvgRGB(10, 9, 16); }

void draw(NVGcontext* vg, int i, float x, float y, float alpha, float lift) {
    const look::Colors c = look::colorsOf(i == 0 ? look::current() : kStrips[i].room);
    const float left = std::floor(i * look::kWidth / kCount), right = std::floor((i + 1) * look::kWidth / kCount);
    const float middle = (left + right) / 2, base = y + kLetterBase - lift;
    look::rect(vg, x + left, y, right - left + 1, look::kHeight, look::fade(c.wall, alpha));
    look::shape(vg, kStrips[i].letter, x + middle, base, kLetterSize, look::fade(c.ink, alpha));
    if (*kStrips[i].letter != 'O')
        return;
    // Half day, half night.
    nvgSave(vg);
    nvgIntersectScissor(vg, x + middle, y, right - middle, look::kHeight);
    look::shape(vg, "O", x + middle, base, kLetterSize,
                Settings::instance().dark_rooms() ? nvgLerpRGBA(c.wall, c.ink, 0.4f) : nvgRGB(15, 20, 64));
    nvgRestore(vg);
}
} // namespace strips
