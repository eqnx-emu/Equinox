//
//  room_details.cpp
//  Equinox
//

#include "room_details.hpp"

#include "Settings.hpp"
#include "look.hpp"

#include <algorithm>
#include <cmath>

using namespace brls;

namespace {

// Places in the room, in its 1280x720 space.
constexpr float kLeft = 616, kRight = 1216;
constexpr float kTop = 112, kBottom = 402;  // the pictures stand here
constexpr float kShotWidth = 386;
constexpr float kCoverWidth = 250, kCoverHeight = 250;
constexpr float kAlone = 300, kFacts = 446, kText = 478, kTextBottom = 590;
constexpr float kNote = 622; // over the hints
constexpr float kTextSize = 20, kLineHeight = 1.32f;
constexpr float kEnterSeconds = 0.35f, kDiveSeconds = 0.5f;
constexpr Time kShotUsec = 4000000;
constexpr float kStickDeadzone = 0.2f;

struct Frame {
    float x, y, w, h;
};

RoomDetails* diver = nullptr;

Frame lerp(const Frame& a, const Frame& b, float k) {
    return {look::mix(a.x, b.x, k), look::mix(a.y, b.y, k), look::mix(a.w, b.w, k), look::mix(a.h, b.h, k)};
}

// Fills the frame, cutting what does not fit.
void fill(NVGcontext* vg, int texture, int tw, int th, const Frame& f, float alpha) {
    const float k = std::max(f.w / tw, f.h / th), w = tw * k, h = th * k;
    nvgBeginPath(vg);
    nvgRect(vg, f.x, f.y, f.w, f.h);
    nvgFillPaint(vg, nvgImagePattern(vg, f.x + (f.w - w) / 2, f.y + (f.h - h) / 2, w, h, 0, texture, alpha));
    nvgFill(vg);
}

// Two lines at most, broken between facts.
std::vector<std::string> factLines(NVGcontext* vg, const std::string& facts) {
    static const std::string between = "  ·  ";
    if (facts.empty())
        return {};
    std::vector<std::string> lines{""};
    for (size_t from = 0; from < facts.size();) {
        const size_t end = std::min(facts.find(between, from), facts.size());
        const std::string fact = facts.substr(from, end - from), longer = lines.back() + between + fact;
        from = end + between.size();
        if (lines.back().empty())
            lines.back() = fact;
        else if (lines.size() == 2 || look::measure(vg, longer, 24, look::boldFont()) <= kRight - kLeft)
            lines.back() = longer;
        else
            lines.push_back(fact);
    }
    for (std::string& line : lines)
        line = look::elided(vg, line, 24, look::boldFont(), kRight - kLeft);
    return lines;
}

} // namespace

RoomDetails::RoomDetails() {
    setFocusable(false);
    setPositionType(PositionType::ABSOLUTE);
    setPositionTop(0);
    setPositionLeft(0);
    setWidth(look::kWidth);
    setHeight(look::kHeight);
}

RoomDetails::~RoomDetails() {
    *alive = false;
    if (diver == this)
        diver = nullptr;
    drop(cover);
    drop(shot);
}

void RoomDetails::drop(Picture& picture) {
    if (picture.texture > 0)
        nvgDeleteImage(Application::getNVGContext(), picture.texture);
    picture.texture = 0;
}

void RoomDetails::load(Picture& picture, const std::string& path, int flags, float width,
                       const std::function<std::string()>& read) {
    if (path == picture.path)
        return;
    picture.path = path;
    const unsigned wanted = picture.ticket->fetch_add(1) + 1;
    if (path.empty()) {
        drop(picture);
        return;
    }
    const int minW = (int)(std::max(width, kShotWidth) * Application::windowScale);
    std::shared_ptr<bool> token = alive;
    Picture* target = &picture;
    async([token, target, ticket = picture.ticket, wanted, path, minW, flags, read] {
        DecodedImage image;
        if (!read)
            image = decodeIfWanted(ticket, wanted, path, minW, 1);
        else if (ticket->load() == wanted)
            image = decodeImageData(read(), minW, 1);
        sync([token, target, ticket, wanted, image, flags] {
            if (!*token || ticket->load() != wanted)
                return;
            // The old picture stays until the new one is ready.
            target->texture > 0 ? nvgDeleteImage(Application::getNVGContext(), target->texture) : void();
            target->texture = 0;
            if (!image.pixels)
                return;
            target->texture = nvgCreateImageRGBA(Application::getNVGContext(), image.width, image.height,
                                                 flags, image.pixels.get());
            target->width = image.width;
            target->height = image.height;
        });
    });
}

void RoomDetails::show(const RoomInfo& next, bool fresh) {
    const bool sameShots = next.shots == info.shots;
    info = next;
    if (fresh) {
        shownAt = getCPUTimeUsec();
        scroll = 0;
    }
    if (fresh || !sameShots) {
        shotAt = 0;
        shotSince = getCPUTimeUsec();
    }
    if (info.cover != cover.path)
        drop(cover);
    if (fresh && !sameShots)
        drop(shot);
    load(cover, info.cover, 0, info.cutOut ? kRight - kLeft : 0, info.readCover);
    load(shot, info.shots.empty() ? "" : info.shots[std::min(shotAt, info.shots.size() - 1)],
         info.pixels ? NVG_IMAGE_NEAREST : 0);
}

void RoomDetails::nextShot() {
    shotSince = getCPUTimeUsec();
    if (info.shots.size() < 2)
        return;
    shotAt = (shotAt + 1) % info.shots.size();
    load(shot, info.shots[shotAt], info.pixels ? NVG_IMAGE_NEAREST : 0);
}

void RoomDetails::dive(std::function<void()> done) {
    if (Settings::instance().reduce_motion() || (shot.texture <= 0 && cover.texture <= 0)) {
        done();
        return;
    }
    diveAt = getCPUTimeUsec();
    diver = this;
    afterDive = std::move(done);
}

void RoomDetails::back() {
    diveAt = 0;
    afterDive = nullptr;
    if (diver == this)
        diver = nullptr;
}

void RoomDetails::endDive() {
    if (diver)
        diver->back();
}

void RoomDetails::drawDive(NVGcontext* vg) {
    if (!diver)
        return;
    const float k = std::min(1.0f, (getCPUTimeUsec() - diver->diveAt) / 1e6f / kDiveSeconds);
    const Picture& picture = diver->shot.texture > 0 ? diver->shot : diver->cover;
    if (picture.texture > 0) {
        const float* m = diver->main;
        fill(vg, picture.texture, picture.width, picture.height,
             lerp({m[0], m[1], m[2], m[3]}, {0, 0, look::kWidth, look::kHeight}, k * k * (3 - 2 * k)), 1);
    }
    if (k >= 1 && diver->afterDive) {
        auto done = std::move(diver->afterDive);
        diver->afterDive = nullptr;
        sync(done);
    }
}

void RoomDetails::draw(NVGcontext* vg, float x, float y, float, float, Style, FrameContext*) {
    const look::Colors c = look::colorsOf(look::current());
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    const float in = Settings::instance().reduce_motion() ? 1 : look::easeOut((now - shownAt) / 1e6f / kEnterSeconds);
    const float slide = (1 - in) * 26;
    auto ink = [&](float alpha) { return a(look::fade(c.ink, alpha * in)); };
    // The words do not fade in: they would blink at every step.
    auto still = [&](float alpha) { return a(look::fade(c.ink, alpha)); };
    auto picture = [&](const Picture& p, const Frame& f) {
        look::rect(vg, f.x + 12, f.y + 12, f.w, f.h, a(look::fade(c.floor, in)));
        fill(vg, p.texture, p.width, p.height, f, getAlpha() * in);
        main[0] = x + f.x, main[1] = y + f.y, main[2] = f.w, main[3] = f.h;
    };

    if (!diveAt && now - shotSince > kShotUsec)
        nextShot();

    nvgSave(vg);
    nvgTranslate(vg, x, y);

    if (!info.big.empty()) {
        const float size = std::min(230.0f, 230 * 560 / std::max(1.0f, look::measure(vg, info.big, 230, look::titleFont())));
        look::text(vg, info.big, kLeft + slide, kBottom - 60, size, look::titleFont(), ink(1), NVG_ALIGN_LEFT, 230);
        if (info.progress >= 0) {
            look::rect(vg, kLeft, kBottom - 26, kRight - kLeft, 14, ink(0.25f));
            look::rect(vg, kLeft, kBottom - 26, (kRight - kLeft) * std::min(1.0f, info.progress), 14, ink(1));
        }
    } else {
        const bool hasShot = !info.shots.empty() && shot.texture > 0;
        const bool hasCover = !info.cover.empty() && cover.texture > 0;
        // The cover first: the picture that grows is the screenshot.
        if (hasCover && info.cutOut) {
            const float k = std::min((kRight - kLeft) / cover.width, (kBottom - kTop) / cover.height);
            const float w = cover.width * k, h = cover.height * k;
            fill(vg, cover.texture, cover.width, cover.height,
                 {(kLeft + kRight - w) / 2 + slide, (kTop + kBottom - h) / 2, w, h}, getAlpha() * in);
        } else if (hasCover) {
            const float boxW = hasShot ? kCoverWidth : 420, boxH = hasShot ? kCoverHeight : kBottom - kTop;
            const float k = std::min(boxW / cover.width, boxH / cover.height);
            picture(cover, {kLeft - slide, kBottom - cover.height * k, cover.width * k, cover.height * k});
        } else if (info.cover.empty() && !info.placeholder.empty()) {
            const Frame f = hasShot ? Frame{kLeft, kBottom - 210, 210, 210} : Frame{kLeft, kTop, 300, kBottom - kTop};
            look::rect(vg, f.x + 12, f.y + 12, f.w, f.h, a(look::fade(c.floor, in)));
            look::rect(vg, f.x, f.y, f.w, f.h, ink(1));
            const float size = hasShot ? 34 : 46;
            const std::vector<std::string> lines =
                look::wrapped(vg, info.placeholder, size, look::titleFont(), f.w - 36, 4);
            for (size_t i = 0; i < lines.size(); i++)
                look::text(vg, lines[i], f.x + 18, f.y + f.h - 20 - (lines.size() - 1 - i) * size, size,
                           look::titleFont(), a(look::fade(c.wall, in)));
        }
        if (hasShot) {
            // Alone it takes the whole side.
            const bool beside = hasCover || !info.placeholder.empty();
            const float coverW =
                hasCover ? cover.width * std::min(kCoverWidth / cover.width, kCoverHeight / cover.height) : 0;
            const float boxW = beside ? std::min(kShotWidth, kRight - kLeft - coverW - 20) : kRight - kLeft;
            const float boxH = kBottom - kTop;
            const float k = std::min(boxW / shot.width, boxH / shot.height), w = shot.width * k, h = shot.height * k;
            picture(shot, {(beside ? kRight - w : kLeft) + slide, kBottom - h, w, h});
        }
    }

    const std::vector<std::string> facts = factLines(vg, info.facts);
    for (size_t i = 0; i < facts.size(); i++)
        look::text(vg, facts[i], kLeft, kFacts + i * 30, 24, look::boldFont(), still(1));

    if (!info.text.empty()) {
        const bool alone = info.big.empty() && info.cover.empty() && info.shots.empty() && info.placeholder.empty();
        const float top = !facts.empty() ? kText - 18 + (facts.size() - 1) * 30 : alone ? kAlone : kFacts - 22;
        nvgFontFaceId(vg, look::textFont());
        nvgFontSize(vg, kTextSize);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgTextLineHeight(vg, kLineHeight);
        float bounds[4];
        nvgTextBoxBounds(vg, kLeft, 0, kRight - kLeft - 16, info.text.c_str(), nullptr, bounds);
        const float hidden = std::max(0.0f, bounds[3] - bounds[1] - (kTextBottom - top));
        const float stick = Application::getControllerState().axes[RIGHT_Y];
        if (std::fabs(stick) > kStickDeadzone)
            scroll += stick * 480 * dt;
        scroll = std::clamp(scroll, 0.0f, hidden);
        nvgSave(vg);
        nvgIntersectScissor(vg, kLeft - 4, top, kRight - kLeft + 8, kTextBottom - top);
        nvgFillColor(vg, still(0.92f));
        nvgTextBox(vg, kLeft, top - scroll, kRight - kLeft - 16, info.text.c_str(), nullptr);
        nvgRestore(vg);
        if (hidden > 0) {
            const float room = kTextBottom - top, bar = std::max(18.0f, room * room / (room + hidden));
            look::rect(vg, kRight - 3, top + (room - bar) * scroll / hidden, 3, bar, ink(0.6f));
        }
        nvgTextLineHeight(vg, 1);
    }

    if (!info.note.empty())
        look::text(vg, look::elided(vg, info.note, 20, look::textFont(), 480), kRight, kNote, 20, look::textFont(),
                   still(0.9f), NVG_ALIGN_RIGHT);

    nvgRestore(vg);
}
