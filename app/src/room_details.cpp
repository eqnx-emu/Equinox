//
//  room_details.cpp
//  Equinox
//

#include "room_details.hpp"

#include "DecodedCache.hpp"
#include "emu/LibraryLog.hpp"
#include "Settings.hpp"
#include "image_viewer.hpp"
#include "launch_intro.hpp"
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
constexpr float kAlone = 300, kFacts = 446, kText = 478;
constexpr float kNote = 622; // over the hints
constexpr float kTextSize = 20, kLineHeight = 1.32f;
constexpr float kEnterSeconds = 0.35f;
constexpr Time kShotUsec = 4000000;
constexpr float kStickDeadzone = 0.2f;

struct Frame {
    float x, y, w, h;
};

void fill(NVGcontext* vg, int texture, int tw, int th, const Frame& f, float alpha) {
    look::picture(vg, texture, tw, th, f.x, f.y, f.w, f.h, alpha);
}

// The figure and its bar move up by this to make room for a graph.
constexpr float kGraphRise = 96, kGraphTop = 322, kGraphBottom = 414;

// A line over a soft fill, as high as its highest sample, and a dashed line
// at the average.
void graph(NVGcontext* vg, const std::vector<float>& samples, const std::string& peak, NVGcolor ink) {
    const float left = kLeft, width = kRight - kLeft, height = kGraphBottom - kGraphTop;
    float top = 0, sum = 0;
    for (float sample : samples) {
        top = std::max(top, sample);
        sum += sample;
    }
    const auto at = [&](size_t i, float& x, float& y) {
        x = left + width * i / std::max<size_t>(samples.size() - 1, 1);
        y = kGraphBottom - (top > 0 ? height * std::clamp(samples[i] / top, 0.0f, 1.0f) : 0);
    };
    look::rect(vg, left, kGraphBottom, width, 2, look::fade(ink, 0.25f));
    if (samples.size() < 2 || top <= 0)
        return;

    float x, y;
    nvgBeginPath(vg);
    nvgMoveTo(vg, left, kGraphBottom);
    for (size_t i = 0; i < samples.size(); i++) {
        at(i, x, y);
        nvgLineTo(vg, x, y);
    }
    nvgLineTo(vg, left + width, kGraphBottom);
    nvgClosePath(vg);
    nvgFillPaint(vg, nvgLinearGradient(vg, 0, kGraphTop, 0, kGraphBottom, look::fade(ink, 0.34f),
                                       look::fade(ink, 0.06f)));
    nvgFill(vg);

    nvgBeginPath(vg);
    for (size_t i = 0; i < samples.size(); i++) {
        at(i, x, y);
        i == 0 ? nvgMoveTo(vg, x, y) : nvgLineTo(vg, x, y);
    }
    nvgLineJoin(vg, NVG_ROUND);
    nvgStrokeWidth(vg, 2.5f);
    nvgStrokeColor(vg, ink);
    nvgStroke(vg);

    const float average = kGraphBottom - height * sum / samples.size() / top;
    for (float dash = left; dash < left + width; dash += 14)
        look::rect(vg, dash, average, 7, 1.5f, look::fade(ink, 0.55f));
    if (!peak.empty())
        look::text(vg, peak, kRight, kGraphTop - 6, 16, look::textFont(), look::fade(ink, 0.85f),
                   NVG_ALIGN_RIGHT);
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
    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            openPictureAt(status.position);
    }));
}

View* RoomDetails::hitTest(Point point) {
    if (getAlpha() == 0.0f || getVisibility() != Visibility::VISIBLE)
        return nullptr;
    for (const Shown& s : shown)
        if (Rect(s.x, s.y, s.w, s.h).pointInside(point))
            return this;
    return nullptr;
}

bool RoomDetails::openPictureAt(Point point) {
    for (const Shown& s : shown)
        if (Rect(s.x, s.y, s.w, s.h).pointInside(point) && s.picture->texture > 0) {
            ImageViewer::open(s.picture->texture, s.picture->width, s.picture->height);
            return true;
        }
    return false;
}

RoomDetails::~RoomDetails() {
    *alive = false;
    drop(cover);
    drop(shot);
}

void RoomDetails::release(int texture) {
    // An open ImageViewer may still show it: then it is the viewer's to free.
    if (texture > 0 && !ImageViewer::adopt(texture))
        nvgDeleteImage(Application::getNVGContext(), texture);
}

void RoomDetails::drop(Picture& picture) {
    release(picture.texture);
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
    // Seen a moment ago: in this frame, from memory, with no read and no
    // decode. Whether the file is still the same is checked off the UI thread.
    const std::string key = read ? "" : decodedKey(path, minW);
    const CachedPixels kept = key.empty() ? CachedPixels{} : DecodedCache::shared().get(key);
    if (kept.pixels) {
        release(picture.texture);
        picture.texture =
            nvgCreateImageRGBA(Application::getNVGContext(), kept.width, kept.height, flags, kept.pixels.get());
        picture.width = kept.width;
        picture.height = kept.height;
    }
    std::shared_ptr<bool> token = alive;
    Picture* target = &picture;
    async([token, target, ticket = picture.ticket, wanted, path, minW, flags, read, key, stamp = kept.stamp,
           hit = kept.pixels != nullptr] {
        DecodedImage image;
        std::string now;
        if (!read) {
            now = fileStamp(path);
            // The same file as the pixels shown: nothing to do.
            const bool same = hit && !now.empty() && now == stamp;
            const int64_t start = emu::liblog::nowUs();
            if (!same)
                image = decodeIfWanted(ticket, wanted, path, minW, 1);
            // Its file's name only, short.
            try {
                const DecodedCache& cache = DecodedCache::shared();
                emu::liblog::note("Details: picture {} {}{}, decoded cache {} pictures, {} KB",
                                  path.substr(path.find_last_of("/\\") + 1, 8),
                                  same            ? "hit"
                                  : !image.pixels ? "miss: not decoded (no longer shown, or unreadable)"
                                  : hit           ? "hit, file changed: decoded again"
                                                  : "miss: decoded",
                                  same ? std::string() : fmt::format(" in {} ms", (emu::liblog::nowUs() - start) / 1000),
                                  cache.count(), cache.bytes() / 1024);
                emu::liblog::flushSoon();
            } catch (...) {
            }
            if (same)
                return;
        } else if (ticket->load() == wanted) {
            image = decodeImageData(read(), minW, 1);
        }
        sync([token, target, ticket, wanted, image, flags, key, now] {
            // Kept even when no longer wanted here: the next look at it is instant.
            if (!key.empty() && image.pixels && !now.empty())
                DecodedCache::shared().put(key, {image.pixels, image.width, image.height, now});
            else if (!key.empty() && now.empty())
                DecodedCache::shared().erase(key);  // the file is gone
            if (!*token || ticket->load() != wanted)
                return;
            // The old picture stays until the new one is ready.
            release(target->texture);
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

bool RoomDetails::scrollBy(float by) {
    if (hidden <= 0)
        return false;
    scroll = std::clamp(scroll + by, 0.0f, hidden);
    return true;
}

void RoomDetails::show(const RoomInfo& next, bool fresh) {
    const bool sameShots = next.shots == info.shots;
    if (next.facts != info.facts || next.text != info.text || next.big != info.big || next.note != info.note ||
        next.placeholder != info.placeholder)
        laid = {};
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
    shown.clear();
    auto picture = [&](const Picture& p, const Frame& f) {
        look::rect(vg, f.x + 12, f.y + 12, f.w, f.h, a(look::fade(c.floor, in)));
        fill(vg, p.texture, p.width, p.height, f, getAlpha() * in);
        shown.push_back({x + f.x, y + f.y, f.w, f.h, &p});
    };

    if (!LaunchIntro::covering() && now - shotSince > kShotUsec)
        nextShot();

    nvgSave(vg);
    nvgTranslate(vg, x, y);

    if (!laid.done) {
        laid.done = true;
        laid.facts = factLines(vg, info.facts);
        if (!info.big.empty())
            laid.bigSize = 230 * 560 / std::max(1.0f, look::measure(vg, info.big, 230, look::titleFont()));
        if (!info.note.empty())
            laid.note = look::elided(vg, info.note, 20, look::textFont(), 480);
        if (!info.text.empty()) {
            nvgFontFaceId(vg, look::textFont());
            nvgFontSize(vg, kTextSize);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgTextLineHeight(vg, kLineHeight);
            float bounds[4];
            nvgTextBoxBounds(vg, kLeft, 0, kRight - kLeft - 16, info.text.c_str(), nullptr, bounds);
            laid.textHeight = bounds[3] - bounds[1];
            nvgTextLineHeight(vg, 1);
        }
    }

    if (!info.big.empty()) {
        // With a graph the figure is smaller and higher.
        const bool graphed = !info.graph.empty();
        const float most = graphed ? 150 : 230, rise = graphed ? kGraphRise : 0;
        const float size = std::min(most, laid.bigSize);
        look::text(vg, info.big, kLeft + slide, kBottom - 60 - rise + (graphed ? 14 : 0), size, look::titleFont(),
                   ink(1), NVG_ALIGN_LEFT, most);
        if (info.progress >= 0) {
            look::rect(vg, kLeft, kBottom - 26 - rise, kRight - kLeft, 14, ink(0.25f));
            look::rect(vg, kLeft, kBottom - 26 - rise, (kRight - kLeft) * std::min(1.0f, info.progress), 14, ink(1));
        }
        if (graphed)
            graph(vg, info.graph, info.graphPeak, still(1));
    } else {
        const bool hasShot = !info.shots.empty() && shot.texture > 0;
        const bool hasCover = !info.cover.empty() && cover.texture > 0;
        // The cover first: the picture that grows is the screenshot.
        if (hasCover && info.cutOut) {
            const float k = std::min((kRight - kLeft) / cover.width, (kBottom - kTop) / cover.height);
            const float w = cover.width * k, h = cover.height * k;
            const Frame f{(kLeft + kRight - w) / 2 + slide, (kTop + kBottom - h) / 2, w, h};
            fill(vg, cover.texture, cover.width, cover.height, f, getAlpha() * in);
            shown.push_back({x + f.x, y + f.y, f.w, f.h, &cover});
        } else if (hasCover) {
            const float boxW = hasShot ? kCoverWidth : 420, boxH = hasShot ? kCoverHeight : kBottom - kTop;
            const float k = std::min(boxW / cover.width, boxH / cover.height);
            picture(cover, {kLeft - slide, kBottom - cover.height * k, cover.width * k, cover.height * k});
        } else if (info.cover.empty() && !info.placeholder.empty() && !(info.coming && !hasShot)) {
            const Frame f = hasShot ? Frame{kLeft, kBottom - 210, 210, 210} : Frame{kLeft, kTop, 300, kBottom - kTop};
            look::rect(vg, f.x + 12, f.y + 12, f.w, f.h, a(look::fade(c.floor, in)));
            look::rect(vg, f.x, f.y, f.w, f.h, ink(1));
            const float size = hasShot ? 34 : 46;
            if (laid.placeholderSize != size) {
                laid.placeholderSize = size;
                laid.placeholder = look::wrapped(vg, info.placeholder, size, look::titleFont(), f.w - 36, 4);
            }
            const std::vector<std::string>& lines = laid.placeholder;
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
        // A picture still downloading or being decoded: say so where it will stand, not an empty side.
        const bool waiting =
            info.coming || (!info.cover.empty() && !hasCover) || (!info.shots.empty() && !hasShot);
        if (waiting && !hasCover && !hasShot)
            look::text(vg, brls::getStr("library/details/loading"), kLeft + slide, (kTop + kBottom) / 2, 24,
                       look::textFont(), still(0.6f));
    }

    const std::vector<std::string>& facts = laid.facts;
    for (size_t i = 0; i < facts.size(); i++)
        look::text(vg, facts[i], kLeft, kFacts + i * 30, 24, look::boldFont(), still(1));

    if (info.text.empty())
        hidden = 0;
    if (!info.text.empty()) {
        const bool alone = info.big.empty() && info.cover.empty() && info.shots.empty() && info.placeholder.empty();
        const float top = !facts.empty() ? kText - 18 + (facts.size() - 1) * 30 : alone ? kAlone : kFacts - 22;
        nvgFontFaceId(vg, look::textFont());
        nvgFontSize(vg, kTextSize);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgTextLineHeight(vg, kLineHeight);
        hidden = std::max(0.0f, laid.textHeight - (textBottom - top));
        const float stick = Application::getControllerState().axes[RIGHT_Y];
        if (std::fabs(stick) > kStickDeadzone)
            scroll += stick * 480 * dt;
        scroll = std::clamp(scroll, 0.0f, hidden);
        nvgSave(vg);
        // Room above the first line for the accent of a capital, as in "É".
        const float lift = std::max(0.0f, 8 - scroll);
        nvgIntersectScissor(vg, kLeft - 4, top - lift, kRight - kLeft + 8, textBottom - top + lift);
        nvgFillColor(vg, still(0.92f));
        nvgTextBox(vg, kLeft, top - scroll, kRight - kLeft - 16, info.text.c_str(), nullptr);
        nvgRestore(vg);
        if (hidden > 0) {
            const float room = textBottom - top, bar = std::max(18.0f, room * room / (room + hidden));
            look::rect(vg, kRight - 3, top + (room - bar) * scroll / hidden, 3, bar, ink(0.6f));
        }
        nvgTextLineHeight(vg, 1);
    }

    if (!laid.note.empty())
        look::text(vg, laid.note, kRight, kNote, 20, look::textFont(), still(0.9f), NVG_ALIGN_RIGHT);

    nvgRestore(vg);
}
