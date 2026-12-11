//
//  room_list.cpp
//  Equinox
//

#include "room_list.hpp"

#include "look.hpp"
#include "RowCursor.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kLeft = 64;
constexpr float kBig = 74, kBigMin = 46, kSmall = 34;
constexpr float kCompactBig = 44, kCompactSmall = 27;
constexpr float kPanStep = 46;
// The rows are touched up to here, past the end of their titles.
constexpr float kBeside = 56;
// The farthest a list coasts after the finger, and how long without a frame ends it.
constexpr float kCoastMost = 30 * kPanStep;
constexpr Time kCoastGapUsec = 100000;
// How far from the middle the rows reach.
constexpr float kAbove = 220, kBelow = 224;
// A long title: seconds still at each end, and pixels a second between them.
constexpr float kSlideWait = 1.2f, kSlideSpeed = 110;

float clamp01(float x) { return std::clamp(x, 0.0f, 1.0f); }

// To the end of the title and back, once.
float slideAt(float seconds, float distance) {
    const float way = distance / kSlideSpeed, t = seconds - kSlideWait;
    const float k = clamp01(std::min(t, 2 * way + kSlideWait - t) / way);
    return k * k * (3 - 2 * k);
}
} // namespace

RoomList::RoomList() {
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    auto move = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) {
            coast = 0;
            return step(direction);
        }, true, true, SOUND_FOCUS_CHANGE);
    };
    move(BUTTON_NAV_UP, -1);
    move(BUTTON_NAV_DOWN, 1);
    auto side = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) {
            panned = coast = 0;
            return total > 0 && onSide && onSide(at, direction);
        }, true, true);
    };
    side(BUTTON_NAV_LEFT, -1);
    side(BUTTON_NAV_RIGHT, 1);
    registerClickAction([this](View*) {
        panned = coast = 0;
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
            // The delta is where the finger was minus where it is: the rows
            // go with it.
            // A finger that lands stops the rows. Any other state that is
            // not a pan comes with the delta of a frame that is over.
            if (status.state == GestureState::UNSURE)
                panned = coast = 0;
            if (status.state != GestureState::START && status.state != GestureState::STAY &&
                status.state != GestureState::END)
                return;
            if (status.state == GestureState::START) {
                panned = coast = 0;
                aside = onAside && status.startPosition.x - getX() > kLeft + textWidth + kBeside && onAside(0);
            }
            if (aside) {
                onAside(status.delta.y);
                return;
            }
            pan(status.delta.y);
            if (status.state == GestureState::END) {
                coast = std::clamp(status.acceleration.distance.y, -kCoastMost, kCoastMost);
                if (coast == 0)
                    panned = 0;
            }
        },
        PanAxis::VERTICAL));
}

// One move a call, however many rows the finger or the coast crossed.
void RoomList::pan(float by) {
    panned += by;
    const int rows = static_cast<int>(panned / kPanStep);
    if (rows == 0 || total == 0)
        return;
    panned -= rows * kPanStep;
    const size_t last = total - 1;
    const size_t next = rows < 0 ? at - std::min(at, static_cast<size_t>(-rows))
                                 : std::min(last, at + static_cast<size_t>(rows));
    // At either end there is nothing left to go.
    if (next == (rows < 0 ? 0 : last))
        panned = coast = 0;
    moveTo(list_cursor::nearestRow(total, next, rows < 0 ? -1 : 1, titles()), true);
}

void RoomList::setCount(size_t count) {
    panned = coast = 0;
    total = count;
    const size_t next = count == 0 ? 0 : list_cursor::nearestRow(count, std::min(at, count - 1), 1, titles());
    if (next != at) {
        at = next;
        position = (float)at;
        speed = 0;
    }
}

bool pageTurned(bool moved) {
    // A held button repeats every 100 ms: only a new press sounds the error.
    static std::chrono::steady_clock::time_point lastEdge;
    const auto now = std::chrono::steady_clock::now();
    if (moved)
        brls::Application::getAudioPlayer()->play(brls::SOUND_FOCUS_CHANGE);
    else if (now - lastEdge > std::chrono::milliseconds(250))
        brls::Application::getAudioPlayer()->play(brls::SOUND_CLICK_ERROR);
    if (!moved)
        lastEdge = now;
    return true;
}

bool RoomList::turnPage(int direction) {
    const size_t from = at;
    select(direction > 0 ? at + pageSize() : at - std::min(at, pageSize()));
    return at != from;
}

void RoomList::select(size_t index, bool animate) {
    panned = coast = 0;
    moveTo(list_cursor::nearestRow(total, index, index < at ? -1 : 1, titles()), animate);
}

void RoomList::moveTo(size_t index, bool animate) {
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
    const size_t next = list_cursor::nearestRow(total, direction < 0 ? at - 1 : at + 1, direction, titles());
    if (next == at)
        return false;  // only group titles are left that way
    moveTo(next, true);
    return true;
}

std::function<bool(size_t)> RoomList::titles() const {
    return [this](size_t i) { return row && row(i).header; };
}

float RoomList::rowY(float d, bool value) const {
    if (compact)
        return anchor + d * 36 + clamp01(d) * 24 - clamp01(-d) * 8;
    return anchor + d * 50 + clamp01(d) * (value ? 46 : 40) - clamp01(-d) * 28;
}

void RoomList::tap(float x, float y) {
    Application::giveFocus(this);
    coast = 0;
    if (x - getX() > kLeft + textWidth + kBeside) {
        if (onTapAside)
            onTapAside({x, y});
        return;
    }
    const float local = y - getY();
    for (size_t i = at > 12 ? at - 12 : 0; i < std::min(total, at + 13); i++) {
        const float base = rowY((float)i - at, false);
        if (local < base - (i == at ? 60 : 34) || local > base + (i == at ? 44 : 12))
            continue;
        const RoomRow item = row ? row(i) : RoomRow{};
        if (item.header)
            return;  // a group's title takes no tap
        if (i != at)
            select(i);
        else if (!item.value.empty() && !item.fixed && !item.off && onSide && local > base + 8)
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
    // Not drawn for a while (another room, a sheet over it): what was left of the coast is not picked up again.
    if (lastFrame && now - lastFrame > kCoastGapUsec)
        panned = coast = 0;
    lastFrame = now;
    if (coast != 0) {
        const float part = std::fabs(coast) < 2 ? coast : coast * (1 - std::exp(-dt * 6));
        coast -= part;
        pan(part);
        if (coast == 0)
            panned = 0;
    }
    look::spring(position, speed, (float)at, 170, dt);
    if (std::fabs(position - at) < 0.002f)
        position = (float)at;
    if (!row)
        return;

    const std::string selected = at < total ? row(at).title : "";
    if (position == at && slidRow == at && slidTitle == selected) {
        rested += dt;
    } else {
        rested = 0;
        slide *= std::exp(-dt * 14);
        if (slide < 0.002f) {
            slide = 0;
            slidRow = at;
            slidTitle = selected;
        }
    }

    const NVGcolor ink = look::colorsOf(look::current()).ink;
    const float reach = compact ? 7.5f : 4.6f;
    const size_t first = (size_t)std::max(0.0f, std::ceil(position - reach));
    for (size_t i = first; i < total && i <= position + reach; i++) {
        const float d = i - position, far = std::fabs(d), big = clamp01(1 - far);
        const RoomRow item = row(i);
        const float down = rowY(d, !item.value.empty());
        const float base = y + down;
        // The rows end before the line on top and the floor.
        const float room = clamp01((down - middle + kAbove) / 34) * clamp01((middle + kBelow - down) / 34);
        if (item.header) {
            // A group's title: small and grey, with the rows of the group under it.
            look::text(vg, look::elided(vg, item.title, 22, look::textFont(), textWidth), x + kLeft + 2, base, 22,
                       look::textFont(), a(look::fade(ink, 0.5f * room * clamp01(reach - far))));
            continue;
        }
        const float alpha = look::mix(item.off ? 0.45f : 0.74f, item.off ? 0.6f : 1, big) * clamp01(reach - far) * room;
        const float small = compact ? kCompactSmall : kSmall, large = compact ? kCompactBig : kBig;

        // The selected title grows as far as it fits.
        float target = large;
        if (big > 0) {
            const float full = look::measure(vg, item.title, large, look::titleFont());
            if (full > textWidth)
                target = std::max(compact ? 30 : kBigMin, std::floor(large * textWidth / full));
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
        const float space = (textWidth * (1 + 0.05f * big) - (item.value.empty() ? 0 : 130 * (1 - big))) / stretch;
        auto title = [&](const std::string& s, float right, float opacity) {
            return look::text(vg, s, right, 0, size, font, a(look::fade(ink, alpha * opacity)), NVG_ALIGN_LEFT,
                              big > 0 ? large : small);
        };
        const std::string fits = look::elided(vg, item.title, size, font, space);
        nvgSave(vg);
        nvgTranslate(vg, x + kLeft, base);
        nvgScale(vg, stretch, 1);
        float w = space * stretch, hidden = 0;
        if (i == slidRow && fits != item.title) {
            hidden = look::measure(vg, item.title, size, font) - space;
            if (rested > 0)
                slide = slideAt(rested, hidden);
        }
        if (hidden * slide > 0) {
            // What the "…" stood for comes in as it leaves.
            const float moved = hidden * slide, in = clamp01(moved / 12);
            const float cut = look::measure(vg, fits, size, font) - look::measure(vg, "…", size, font);
            auto part = [&](float from, float to, float opacity) {
                nvgSave(vg);
                nvgIntersectScissor(vg, from, -size, to - from, size * 1.4f);
                title(item.title, -moved, opacity);
                nvgRestore(vg);
            };
            part(-2, cut, 1);
            part(cut, space, in);
            title("…", cut, 1 - in);
        } else {
            w = title(fits, 0, 1) * stretch;
        }
        nvgRestore(vg);
        if (!item.value.empty() && big < 0.34f)
            look::text(vg,
                       look::elided(vg, item.value, 21, look::textFont(), std::max(150.0f, textWidth - w - 14)),
                       x + kLeft + w + 14, base, 21, look::textFont(), a(look::fade(ink, alpha * (1 - big * 3))));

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
}
