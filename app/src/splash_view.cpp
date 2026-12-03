//
//  splash_view.cpp
//  Equinox
//

#include "splash_view.hpp"
#include "Settings.hpp"
#include "Updater.hpp"
#include "look.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

using namespace brls;

namespace {
// Timeline, in seconds from the first drawn frame.
constexpr float kRiseTime = 0.44f, kRiseStep = 0.05f;
constexpr float kOut = 1.08f, kOutTime = 0.56f, kLetterOut = 0.24f;
constexpr float kFloorIn = 1.10f, kFloorTime = 0.36f;
constexpr float kWordsIn = 1.42f, kEnd = 1.72f;
constexpr float kStill = 0.9f; // the name alone, with reduced motion
constexpr float kLetterSize = 278, kLetterBase = 450;

struct Strip {
    const char* room;
    const char* letter;
};
// The first one is the room the app opens in.
constexpr Strip kStrips[] = {{"pc", "E"},        {"hosts", "Q"}, {"gba", "U"},     {"ps1", "I"},
                             {"downloads", "N"}, {"snes", "O"},  {"settings", "X"}};
constexpr int kCount = std::size(kStrips);

float progress(float t, float from, float length) {
    return std::clamp((t - from) / length, 0.0f, 1.0f);
}

// CSS cubic-bezier.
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

void drawStrip(NVGcontext* vg, int i, float x, float y, float alpha = 1) {
    const look::Colors c = look::colorsOf(i == 0 ? look::current() : kStrips[i].room);
    const float left = std::floor(i * look::kWidth / kCount), right = std::floor((i + 1) * look::kWidth / kCount);
    const float middle = (left + right) / 2;
    look::rect(vg, x + left, y, right - left + 1, look::kHeight, look::fade(c.wall, alpha));
    look::shape(vg, kStrips[i].letter, x + middle, y + kLetterBase, kLetterSize, look::fade(c.ink, alpha));
    if (*kStrips[i].letter != 'O')
        return;
    // Half day, half night.
    nvgSave(vg);
    nvgIntersectScissor(vg, x + middle, y, right - middle, look::kHeight);
    look::shape(vg, "O", x + middle, y + kLetterBase, kLetterSize,
                Settings::instance().dark_rooms() ? nvgLerpRGBA(c.wall, c.ink, 0.4f) : nvgRGB(15, 20, 64));
    nvgRestore(vg);
}
} // namespace

SplashView::SplashView(View* home) : home(home) {
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);
    setFocusable(true);
    setHideHighlight(true);

    // Any button skips the animation.
    for (int b = 0; b < (int)_BUTTON_MAX; b++)
        registerAction(
            "", (ControllerButton)b,
            [this](View*) {
                finish();
                return true;
            },
            true);
    addGestureRecognizer(new TapGestureRecognizer(this, [this]() { finish(); }));
}

void SplashView::show() {
    View* home = Application::getActivitiesStack().back()->getContentView();
    Application::pushActivity(new Activity(new SplashView(home)),
                              TransitionAnimation::NONE);
}

void SplashView::finish() {
    if (closing)
        return;
    closing = true;
    home->setAlpha(1);
    // Not from inside draw or an action: the view would free itself mid-call.
    // Then an update a previous run downloaded is offered, over the home
    // screen: a dialog opened earlier would be the activity popped here.
    brls::sync([] {
        Application::popActivity(TransitionAnimation::NONE,
                                 [] { brls::sync([] { Updater::offerStaged(); }); });
    });
}

void SplashView::draw(NVGcontext* vg, float x, float y, float width,
                      float height, Style style, FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    // Counted from the first frame, so a slow start doesn't eat the animation.
    if (start == 0)
        start = now;
    const float t = (float)(now - start) / 1000000.0f;
    const bool still = Settings::instance().reduce_motion();
    if (t >= (still ? kStill : kEnd))
        finish();
    if (closing)
        return;

    // The home shows its wall first and then, with the floor in place, its words.
    // Never 0: borealis would not draw the wall either.
    if (!still)
        home->setAlpha(std::max(0.004f, progress(t, kWordsIn, kEnd - kWordsIn)));

    if (still || t < kOut) {
        look::rect(vg, x, y, width, height, nvgRGB(10, 9, 16));
        for (int i = 0; i < kCount; i++) {
            const float up = still ? 1 : slowing(progress(t, i * kRiseStep, kRiseTime));
            drawStrip(vg, i, x, y + (1 - up) * look::kHeight);
        }
        return;
    }

    const look::Colors c = look::colorsOf(look::current());
    drawStrip(vg, 0, x, y, 1 - progress(t, kOut, kLetterOut));
    const float floor = slowing(progress(t, kFloorIn, kFloorTime));
    if (floor < 1) {
        const float under = look::kHeight - look::kFloor;
        look::rect(vg, x, y + look::kFloor, width, under, c.wall);
        look::rect(vg, x, y + look::kFloor + (1 - floor) * under, width, under, c.floor);
    }
    const float out = ease(progress(t, kOut, kOutTime), 0.7f, 0, 0.2f, 1);
    for (int i = 1; i < kCount; i++)
        drawStrip(vg, i, x + out * look::kWidth, y);
}
