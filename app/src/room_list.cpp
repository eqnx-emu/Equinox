//
//  room_list.cpp
//  Equinox
//

#include "room_list.hpp"

#include "Settings.hpp"
#include "look.hpp"

#include <algorithm>
#include <cmath>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kLeft = 64;
constexpr float kBig = 74, kBigMin = 46, kSmall = 34;
constexpr float kCompactBig = 44, kCompactSmall = 27;
constexpr float kPanStep = 46;
// How far from the selected row the others reach.
constexpr float kAbove = 236, kBelow = 224;

float clamp01(float x) { return std::clamp(x, 0.0f, 1.0f); }
} // namespace

RoomList::RoomList() {
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    auto move = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) { return step(direction); }, true, true,
                       SOUND_FOCUS_CHANGE);
    };
    move(BUTTON_NAV_UP, -1);
    move(BUTTON_NAV_DOWN, 1);
    auto side = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) {
            return total > 0 && onSide && onSide(at, direction);
        }, true, true);
    };
    side(BUTTON_NAV_LEFT, -1);
    side(BUTTON_NAV_RIGHT, 1);
    registerClickAction([this](View*) {
        if (total > 0 && onPick && !(row && row(at).off))
            onPick(at);
        return true;
    });

    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound* sound) {
        if (status.state == GestureState::END)
            tap(status.position.x, status.position.y);
    }));
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            if (status.state == GestureState::START)
                panned = 0;
            panned -= status.delta.y;
            while (std::fabs(panned) >= kPanStep) {
                const int direction = panned > 0 ? 1 : -1;
                panned -= direction * kPanStep;
                if (!step(direction))
                    break;
            }
        },
        PanAxis::VERTICAL));
}

void RoomList::setCount(size_t count) {
    total = count;
    const size_t next = count == 0 ? 0 : std::min(at, count - 1);
    if (next != at) {
        at = next;
        position = (float)at;
        speed = 0;
    }
}

void RoomList::select(size_t index, bool animate) {
    if (total == 0)
        return;
    index = std::min(index, total - 1);
    // A far jump only slides in the last rows.
    if (!animate)
        position = (float)index;
    else if (std::fabs(position - index) > 8)
        position = index + (position > index ? 8.0f : -8.0f);
    if (index == at)
        return;
    at = index;
    if (onMove)
        onMove(at);
}

bool RoomList::step(int direction) {
    if (total == 0 || (direction < 0 ? at == 0 : at + 1 >= total))
        return false;
    select(at + direction);
    return true;
}

float RoomList::rowY(float d, bool value) const {
    if (compact)
        return anchor + d * 36 + clamp01(d) * 24 - clamp01(-d) * (8 + lift);
    return anchor + d * 50 + clamp01(d) * (value ? 46 : 40) - clamp01(-d) * (28 + lift);
}

void RoomList::tap(float x, float y) {
    Application::giveFocus(this);
    const float local = y - getY();
    for (size_t i = at > 12 ? at - 12 : 0; i < std::min(total, at + 13); i++) {
        const float base = rowY((float)i - at, false);
        if (local < base - (i == at ? 60 : 34) || local > base + (i == at ? 44 : 12))
            continue;
        const RoomRow item = row ? row(i) : RoomRow{};
        if (i != at)
            select(i);
        else if (!item.value.empty() && !item.off && onSide && local > base + 8)
            onSide(at, x - getX() < kLeft + 40 ? -1 : 1);
        else if (onPick && !(row && row(at).off))
            onPick(at);
        return;
    }
}

void RoomList::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                    FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    look::spring(position, speed, (float)at, 170, dt);
    if (std::fabs(position - at) < 0.002f)
        position = (float)at;
    if (!row)
        return;

    const NVGcolor ink = look::colorsOf(look::current()).ink;
    float liftTo = 0;
    const float reach = compact ? 7.5f : 4.6f;
    const size_t first = (size_t)std::max(0.0f, std::ceil(position - reach));
    for (size_t i = first; i < total && i <= position + reach; i++) {
        const float d = i - position, far = std::fabs(d), big = clamp01(1 - far);
        const RoomRow item = row(i);
        const float down = rowY(d, !item.value.empty());
        const float base = y + down;
        // The rows end before the line on top and the floor.
        const float room = clamp01((down - anchor + kAbove) / 34) * clamp01((anchor + kBelow - down) / 34);
        const float alpha = look::mix(item.off ? 0.45f : 0.74f, item.off ? 0.6f : 1, big) * clamp01(reach - far) * room;
        const float small = compact ? kCompactSmall : kSmall, large = compact ? kCompactBig : kBig;

        // The selected title shrinks to fit, then takes a second line above.
        float target = large;
        std::vector<std::string> lines{item.title};
        if (big > 0) {
            const float full = look::measure(vg, item.title, large, look::titleFont());
            if (full > textWidth)
                target = std::max(compact ? 30 : kBigMin, std::floor(large * textWidth / full));
            if (full * target / large > textWidth + 1)
                lines = look::wrapped(vg, item.title, target, look::titleFont(), textWidth, 2);
            if (i == at && lines.size() > 1)
                liftTo = target * 0.92f;
        }
        const float size = look::mix(small, target, big);
        // The thin title turns into the bold one with no jump in its width.
        const bool heavy = big > 0.5f;
        const int font = heavy ? look::titleFont() : look::titleThinFont();
        float stretch = 1;
        if (big > 0 && big < 1 && !item.title.empty()) {
            const float ratio = look::measure(vg, item.title, large, look::titleFont()) /
                                std::max(1.0f, look::measure(vg, item.title, large, look::titleThinFont()));
            stretch = heavy ? look::mix(1 / ratio, 1, big) : look::mix(1, ratio, big);
        }
        auto title = [&](const std::string& line, float right, float up, float opacity) {
            nvgSave(vg);
            nvgTranslate(vg, x + kLeft + right, base - up);
            nvgScale(vg, stretch, 1);
            const float w = look::text(vg, line, 0, 0, size, font, a(look::fade(ink, alpha * opacity)),
                                       NVG_ALIGN_LEFT, big > 0 ? large : small);
            nvgRestore(vg);
            return w * stretch;
        };
        const float space = textWidth * (1 + 0.05f * big) - (item.value.empty() ? 0 : 130 * (1 - big));
        const float two = lines.size() > 1 ? clamp01((big - 0.34f) * 2) : 0;
        if (two > 0) {
            // The first line rises, then the rest goes from its right to under it.
            const float w = title(lines[0], 0, size * 0.92f * std::min(1.0f, two * 2), 1);
            if (two < 0.5f) {
                title(look::elided(vg, " " + lines[1], size, font, (space - w) / stretch), w, 0, 1 - two * 2);
            } else {
                title(lines[1], 0, 0, two * 2 - 1);
            }
        } else {
            const float w = title(look::elided(vg, item.title, size, font, space / stretch), 0, 0, 1);
            if (!item.value.empty() && big < 0.34f)
                look::text(vg, look::elided(vg, item.value, 21, look::textFont(), 150), x + kLeft + w + 14, base,
                           21, look::textFont(), a(look::fade(ink, alpha * (1 - big * 3))));
        }

        // One row's fades out while the next one's fades in. The upper one goes
        // first: the title below it comes up over it.
        const float under = clamp01(big * 4 - (compact ? 2.4f : d < 0 ? 2 : 1.4f));
        if (under <= 0)
            continue;
        const NVGcolor soft = a(look::fade(ink, under));
        const float line = base + (compact ? 27 : 35);
        if (!item.value.empty()) {
            const bool arrows = onSide && !item.off && !item.fixed;
            float tx = x + kLeft + 2;
            auto arrow = [&](float tip, float back) {
                nvgBeginPath(vg);
                nvgMoveTo(vg, tip, line - 9);
                nvgLineTo(vg, back, line - 18);
                nvgLineTo(vg, back, line);
                nvgClosePath(vg);
                nvgFillColor(vg, soft);
                nvgFill(vg);
            };
            if (arrows) {
                arrow(tx, tx + 14);
                tx += 28;
            }
            const float w = look::text(vg, look::elided(vg, item.value, 26, look::textFont(), textWidth - 70), tx,
                                       line, 26, look::textFont(), soft);
            if (arrows)
                arrow(tx + w + 28, tx + w + 14);
        } else if (!item.sub.empty()) {
            look::text(vg, look::elided(vg, item.sub, 24, look::textFont(), textWidth), x + kLeft + 2, line, 24,
                       look::textFont(), soft);
        }
    }
    lift = Settings::instance().reduce_motion() ? liftTo : look::mix(lift, liftTo, 1 - std::exp(-dt * 16));
}
