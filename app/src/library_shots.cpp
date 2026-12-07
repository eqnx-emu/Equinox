//
//  library_shots.cpp
//  Equinox
//

#include "library_shots.hpp"

#if defined(EQX_EMU_UI)

#include "LibraryQuery.hpp"
#include "look.hpp"
#include "room_frame.hpp"

#include <algorithm>
#include <cmath>

using namespace brls;
using namespace brls::literals;

namespace {

constexpr float kSwipe = 80;  // a finger that went this far sideways asked for the next one
constexpr Time kHintsUsec = 3 * 1000000ll;

LibraryShots* openShots = nullptr;

}  // namespace

void LibraryShots::open(size_t count, std::function<Shot(size_t)> shot) {
    if (openShots || count == 0 || !shot)
        return;
    Application::pushActivity(new Activity(new LibraryShots(count, std::move(shot))), TransitionAnimation::FADE);
}

LibraryShots::LibraryShots(size_t total, std::function<Shot(size_t)> source)
    : Box(Axis::ROW), count(total), shot(std::move(source)) {
    openShots = this;
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    hints = new RoomHints();
    addView(hints);

    registerAction("hints/back"_i18n, BUTTON_B, [this](View*) {
        close();
        return true;
    }, false, false, SOUND_BACK);
    const auto go = [this](const std::string& hint, ControllerButton button, int direction) {
        registerAction(hint, button, [this, direction](View*) {
            step(direction);
            return true;
        }, hint.empty(), true, SOUND_FOCUS_CHANGE);
    };
    go("catalog/previous"_i18n, BUTTON_LB, -1);
    go("catalog/next"_i18n, BUTTON_RB, 1);
    go("", BUTTON_NAV_LEFT, -1);
    go("", BUTTON_NAV_RIGHT, 1);
    // Nothing else moves: the focus stays on the picture.
    for (const ControllerButton button : {BUTTON_A, BUTTON_NAV_UP, BUTTON_NAV_DOWN})
        registerAction("", button, [](View*) { return true; }, true, false, SOUND_NONE);

    // A finger across goes to the next or the one before; a touch shows or hides what is under the picture.
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            if (status.state != GestureState::END)
                return;
            const float across = status.position.x - status.startPosition.x;
            if (std::fabs(across) >= kSwipe)
                step(across < 0 ? 1 : -1);
        },
        PanAxis::HORIZONTAL));
    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state != GestureState::END)
            return;
        hintsUntil = getCPUTimeUsec() < hintsUntil ? 0 : getCPUTimeUsec() + kHintsUsec;
    }));
    step(0);
}

LibraryShots::~LibraryShots() {
    *alive = false;
    for (auto& [index, picture] : kept)
        drop(picture);
    if (openShots == this)
        openShots = nullptr;
}

void LibraryShots::close() {
    if (closing)
        return;
    closing = true;
    Application::popActivity(TransitionAnimation::FADE);
}

void LibraryShots::drop(Picture& picture) {
    picture.ticket->fetch_add(1);  // one being decoded is not wanted any more
    if (picture.texture > 0)
        nvgDeleteImage(Application::getNVGContext(), picture.texture);
    picture.texture = 0;
}

void LibraryShots::step(int direction) {
    at = library::shotStep(at, count, direction);
    hintsUntil = getCPUTimeUsec() + kHintsUsec;
    setActionAvailable(BUTTON_LB, at > 0);
    setActionAvailable(BUTTON_RB, at + 1 < count);
    Application::getGlobalHintsUpdateEvent()->fire();
}

// The one shown and its neighbours: the others leave the memory, and each of
// these is decoded once its file is on the card.
void LibraryShots::keep() {
    const library::ShotWindow window = library::shotWindow(at, count);
    for (auto it = kept.begin(); it != kept.end();) {
        if (window.has(it->first)) {
            ++it;
            continue;
        }
        drop(it->second);
        it = kept.erase(it);
    }
    for (size_t index = window.first; index < window.first + window.count; index++) {
        Picture& picture = kept[index];
        if (picture.state != State::Coming || picture.decoding)
            continue;
        const Shot now = shot(index);
        if (now.state == State::Failed)
            picture.state = State::Failed;
        if (now.state != State::Here)
            continue;
        picture.decoding = true;
        // No larger than the screen needs.
        const int minW = static_cast<int>(look::kWidth * Application::windowScale);
        const int minH = static_cast<int>(look::kHeight * Application::windowScale);
        std::shared_ptr<bool> token = alive;
        reader.async([this, token, index, ticket = picture.ticket, path = now.path, minW, minH] {
            const DecodedImage image = decodeIfWanted(ticket, 0, path, minW, minH);
            sync([this, token, index, ticket, image] {
                if (!*token)
                    return;
                const auto found = kept.find(index);
                if (found == kept.end() || found->second.ticket != ticket)
                    return;
                Picture& picture = found->second;
                picture.decoding = false;
                if (image.pixels)
                    picture.texture = nvgCreateImageRGBA(Application::getNVGContext(), image.width, image.height, 0,
                                                         image.pixels.get());
                picture.width = image.width;
                picture.height = image.height;
                picture.state = picture.texture > 0 ? State::Here : State::Failed;
            });
        });
    }
}

void LibraryShots::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                        FrameContext* ctx) {
    keep();
    const look::Colors colors = look::colorsOf(look::current());
    // The whole picture, in its shape, on black, as large as the screen takes it.
    const float room = look::kHeight;
    const bool strip = getCPUTimeUsec() < hintsUntil;
    hints->setVisibility(strip ? Visibility::VISIBLE : Visibility::INVISIBLE);
    look::rect(vg, x, y, look::kWidth, look::kHeight, a(nvgRGB(6, 6, 8)));

    const Picture& picture = kept[at];
    if (picture.state == State::Here && picture.width > 0 && picture.height > 0) {
        const float k = std::min(look::kWidth / picture.width, room / picture.height);
        const float w = picture.width * k, h = picture.height * k;
        look::picture(vg, picture.texture, picture.width, picture.height, x + (look::kWidth - w) / 2,
                      y + (room - h) / 2, w, h, getAlpha());
    } else {
        const std::string text = picture.state == State::Failed ? "catalog/shots/failed"_i18n
                                                                : "catalog/shots/loading"_i18n;
        look::text(vg, look::elided(vg, text, 24, look::boldFont(), look::kWidth - 128), x + look::kWidth / 2,
                   y + room / 2, 24, look::boldFont(), a(nvgRGBAf(1, 1, 1, 0.85f)), NVG_ALIGN_CENTER);
    }
    // "3 of 8": on the floor with the hints, else alone in its corner.
    const std::string place = brls::getStr("torrents/of", at + 1, count);
    if (strip) {
        look::rect(vg, x, y + look::kFloor, look::kWidth, look::kHeight - look::kFloor,
                   a(look::fade(colors.floor, 0.88f)));
    } else {
        const float wide = look::measure(vg, place, 23, look::boldFont()) + 32;
        look::rect(vg, x + look::kWidth - 48 - wide, y + 643, wide, 40, a(nvgRGBAf(0, 0, 0, 0.6f)));
    }
    look::text(vg, place, x + look::kWidth - 64, y + 668.5f, 23, look::boldFont(),
               a(strip ? colors.ink : nvgRGBAf(1, 1, 1, 0.9f)), NVG_ALIGN_RIGHT);
    Box::draw(vg, x, y, width, height, style, ctx);
}

#endif // EQX_EMU_UI
