//
//  launch_intro.cpp
//  Equinox
//

#include "launch_intro.hpp"
#include "IntroTimeline.hpp"
#include "Settings.hpp"
#include "look.hpp"
#include "name_strips.hpp"
#include "room_frame.hpp"

using namespace brls;
using namespace brls::literals;
using namespace strips;

namespace {
constexpr float kLift = 10; // the most a letter rises while breathing
constexpr float kSide = 64;
const NVGcolor kWords = nvgRGB(244, 240, 232);

float secondsSince(Time since) { return (getCPUTimeUsec() - since) / 1e6f; }

// The strips going up one after the other, `out` of the way to the right.
void drawStrips(NVGcontext* vg, float t, bool still, float out, bool breathing) {
    for (int i = 0; i < kCount; i++) {
        const float up = still ? 1 : slowing(progress(t, i * intro::kRiseStep, intro::kRiseTime));
        strips::draw(vg, i, out * look::kWidth, (1 - up) * look::kHeight, 1,
                     breathing ? kLift * intro::breath(t, i) : 0);
    }
}

// From clear at `top` to the backdrop at the bottom of the screen, for words.
void shade(NVGcontext* vg, float top, float alpha) {
    nvgBeginPath(vg);
    nvgRect(vg, 0, top, look::kWidth, look::kHeight - top);
    nvgFillPaint(vg, nvgLinearGradient(vg, 0, top, 0, top + 120, look::fade(backdrop(), 0),
                                       look::fade(backdrop(), 0.9f * alpha)));
    nvgFill(vg);
}
} // namespace

void LaunchIntro::ready() {
    if (shownAt < 0)
        shownAt = since ? secondsSince(since) : 0;
}

void LaunchIntro::fail(std::string why) {
    failure = why.empty() ? "error/stream_start"_i18n : std::move(why);
    cancelling = false;
}

void LaunchIntro::draw(NVGcontext* vg, float alpha) {
    if (gone)
        return;
    // Counted from the first frame, so a slow start doesn't eat the entrance.
    if (since == 0)
        since = getCPUTimeUsec();
    const float t = secondsSince(since);
    const bool still = Settings::instance().reduce_motion();

    float out = 0;
    if (shownAt >= 0 && !failed()) {
        const float from = intro::leaveAt(shownAt, still);
        out = still ? (t >= from) : leaving(progress(t, from, intro::kOutTime));
        if (out >= 1) {
            gone = true;
            return;
        }
    }

    nvgSave(vg);
    nvgGlobalAlpha(vg, alpha);
    if (out == 0)
        look::rect(vg, 0, 0, look::kWidth, look::kHeight, backdrop());
    drawStrips(vg, t, still, out, !still && !failed());

    if (failed()) {
        shade(vg, 400, 1);
        look::text(vg, look::elided(vg, getStr("streaming/intro_failed", title), 36, look::titleFont(), 1150),
                   kSide, 560, 36, look::titleFont(), kWords);
        float y = 598;
        for (const std::string& line : look::wrapped(vg, failure, 23, look::textFont(), 1150, 2)) {
            look::text(vg, line, kSide, y, 23, look::textFont(), look::fade(kWords, 0.8f));
            y += 30;
        }
        float x = kSide;
        for (const auto& [button, label] : {std::pair{BUTTON_A, "app_list/retry"_i18n}, {BUTTON_B, "hints/back"_i18n}}) {
            const std::string name = buttonName(button);
            const float square = std::max(kHintSquare, look::measure(vg, name, 24, look::boldFont()) + 14);
            drawButton(vg, name, x, 650, square, kWords, backdrop());
            x += square + 12;
            x += look::text(vg, label, x, 675.5f, 23, look::textFont(), kWords) + 30;
        }
    } else {
        // Words only once the name is up, and gone with it.
        const float words = (still ? 1 : progress(t, intro::kEntrance, 0.3f)) * (1 - out);
        const std::string line = cancelling          ? "streaming/intro_cancelling"_i18n
                                 : t >= intro::kSlow ? "streaming/intro_slow"_i18n
                                                     : getStr("streaming/intro_opening", title);
        shade(vg, 560, words);
        look::text(vg, look::elided(vg, line, 26, look::textFont(), 1150), look::kWidth / 2, 670, 26,
                   look::textFont(), look::fade(kWords, words), NVG_ALIGN_CENTER);
    }
    nvgRestore(vg);
}

void LaunchIntro::cover(std::function<void()> then) {
    coverSince = getCPUTimeUsec();
    afterCover = std::move(then);
}

void LaunchIntro::uncover() {
    coverSince = 0;
    afterCover = nullptr;
}

void LaunchIntro::drawCover(NVGcontext* vg) {
    if (!coverSince)
        return;
    const float t = secondsSince(coverSince);
    const bool still = Settings::instance().reduce_motion();
    // The strips rise over the room, then all of it turns the colour the game
    // starts on.
    const float solid = still ? 1 : progress(t, intro::kEntrance, intro::kCoverFade);
    if (solid < 1)
        drawStrips(vg, t, still, 0, false);
    look::rect(vg, 0, 0, look::kWidth, look::kHeight, look::fade(backdrop(), solid));
    if (solid >= 1 && afterCover) {
        auto then = std::move(afterCover);
        afterCover = nullptr;
        sync(then);
    }
}
