//
//  splash_view.cpp
//  Equinox
//

#include "splash_view.hpp"
#include "Settings.hpp"
#include "Updater.hpp"
#include "look.hpp"
#include "name_strips.hpp"
#include "torrents_view.hpp"

#include <algorithm>

using namespace brls;

namespace {
using namespace strips;

// Timeline, in seconds from the first drawn frame.
constexpr float kRiseTime = 0.44f, kRiseStep = 0.05f;
constexpr float kOut = 1.08f, kOutTime = 0.56f, kLetterOut = 0.24f;
constexpr float kFloorIn = 1.10f, kFloorTime = 0.36f;
constexpr float kWordsIn = 1.42f, kEnd = 1.72f;
constexpr float kStill = 0.9f; // the name alone, with reduced motion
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
                                 [] {
                                     brls::sync([] {
                                         Updater::offerStaged();
#if defined(EQX_EMU_UI)
                                         offerInterruptedInstalls();
#endif
                                     });
                                 });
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
        look::rect(vg, x, y, width, height, backdrop());
        for (int i = 0; i < kCount; i++) {
            const float up = still ? 1 : slowing(progress(t, i * kRiseStep, kRiseTime));
            strips::draw(vg, i, x, y + (1 - up) * look::kHeight);
        }
        return;
    }

    const look::Colors c = look::colorsOf(look::current());
    strips::draw(vg, 0, x, y, 1 - progress(t, kOut, kLetterOut));
    const float floor = slowing(progress(t, kFloorIn, kFloorTime));
    if (floor < 1) {
        const float under = look::kHeight - look::kFloor;
        look::rect(vg, x, y + look::kFloor, width, under, c.wall);
        look::rect(vg, x, y + look::kFloor + (1 - floor) * under, width, under, c.floor);
    }
    const float out = leaving(progress(t, kOut, kOutTime));
    for (int i = 1; i < kCount; i++)
        strips::draw(vg, i, x + out * look::kWidth, y);
}
