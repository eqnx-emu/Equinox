//
//  library_grid.cpp
//  Equinox
//

#include "library_grid.hpp"

#include "look.hpp"

#include <algorithm>
#include <cmath>

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#endif

using namespace brls;

namespace {
// In the room's 1280x720 space.
// The grid ends above the name of the selected game, which LibraryView draws on the wall.
constexpr float kLeft = 64, kTop = 128, kBottom = look::kFloor - 46;
constexpr float kGap = 16;
constexpr float kCardWidth = (look::kWidth - 2 * kLeft - (LibraryGrid::kColumns - 1) * kGap) / LibraryGrid::kColumns;
// No title under a cover: the art has its name. A row is a cover and the gap.
constexpr float kCoverHeight = kCardWidth;
constexpr float kRowHeight = kCoverHeight + kGap;
// The floor of the text on a cover: a badge or a count there is read from the couch.
constexpr float kBadgeSize = 20;
constexpr float kEdge = 8;  // around the selected card, inside the view
// A page of the library has eight rows: none of its covers is decoded while the D-pad moves.
constexpr size_t kRowsAround = 8;

size_t rowsOf(size_t count) { return (count + LibraryGrid::kColumns - 1) / LibraryGrid::kColumns; }

// As an applet the console has little memory: no page is kept, and only the textures on the screen.
// Same test as torrent_service.cpp appletMode().
bool keepsPage() {
#if defined(PLATFORM_SWITCH)
    const AppletType at = appletGetAppletType();
    return at == AppletType_Application || at == AppletType_SystemApplication;
#else
    return true;
#endif
}
} // namespace

LibraryGrid::LibraryGrid() {
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    const auto move = [this](ControllerButton button, int columns, int rows) {
        registerAction("", button, [this, columns, rows](View*) { return step(columns, rows); }, true, true,
                       SOUND_FOCUS_CHANGE);
    };
    move(BUTTON_NAV_LEFT, -1, 0);
    move(BUTTON_NAV_RIGHT, 1, 0);
    move(BUTTON_NAV_UP, 0, -1);
    move(BUTTON_NAV_DOWN, 0, 1);
    registerClickAction([this](View*) {
        if (total > 0 && onPick)
            onPick(at);
        return true;
    });
    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            tap(status.position.x, status.position.y);
    }));
    addGestureRecognizer(
        new PanGestureRecognizer([this](PanGestureStatus status, Sound*) { drag(status); }, PanAxis::VERTICAL));
}

LibraryGrid::~LibraryGrid() {
    *alive = false;
    for (auto& [key, cover] : covers)
        drop(cover);
    forgetKept();
}

void LibraryGrid::drop(Cover& cover) {
    cover.ticket->fetch_add(1);
    if (cover.texture > 0)
        nvgDeleteImage(Application::getNVGContext(), cover.texture);
    cover.texture = 0;
    cover.state = Cover::State::Unread;
}

void LibraryGrid::forgetKept() {
    for (Kept& gone : kept)
        drop(gone.cover);
    kept.clear();
    // Decoded pictures not yet made into textures: no draw runs while the grid is hidden, so they
    // go now. Their covers are dropped too, so they ask again when shown (not stuck in Reading).
    for (Upload& upload : uploads) {
        const auto found = covers.find(upload.key);
        if (found != covers.end() && found->second.ticket == upload.ticket)
            drop(found->second);
    }
    uploads.clear();
}

void LibraryGrid::keep(const std::string& key, Cover& cover) {
    if (cover.state != Cover::State::Shown || cover.texture <= 0 || !keepsPage()) {
        drop(cover);
        return;
    }
    kept.push_back({key, std::move(cover)});
    while (kept.size() > kKeptCovers) {
        drop(kept.front().cover);
        kept.pop_front();
    }
}

LibraryGrid::Cover& LibraryGrid::coverOf(const GridCard& shown) {
    if (const auto found = covers.find(shown.key); found != covers.end())
        return found->second;
    Cover& cover = covers[shown.key];
    // Back on the screen: the texture kept from a page back, when the file is the same.
    for (auto it = kept.begin(); it != kept.end(); ++it) {
        if (it->key != shown.key)
            continue;
        if (it->cover.path == shown.cover)
            cover = std::move(it->cover);
        else
            drop(it->cover);
        kept.erase(it);
        break;
    }
    return cover;
}

void LibraryGrid::setCount(size_t count) {
    cards.clear();
    total = count;
    at = count == 0 ? 0 : std::min(at, count - 1);
    goal = std::min(goal, lastScroll());
    scroll = std::min(scroll, lastScroll());
    showSelected(false);
}

float LibraryGrid::lastScroll() const {
    return std::max(0.0f, rowsOf(total) * kRowHeight - (kBottom - kTop));
}

void LibraryGrid::showSelected(bool animate) {
    if (total == 0)
        return;
    const float top = (at / kColumns) * kRowHeight;
    if (top - kEdge < goal)
        goal = top - kEdge;
    if (top + kRowHeight > goal + (kBottom - kTop))
        goal = top + kRowHeight - (kBottom - kTop);
    goal = std::clamp(goal, 0.0f, lastScroll());
    if (!animate) {
        scroll = goal;
        speed = 0;
    }
}

void LibraryGrid::select(size_t index, bool animate) {
    if (total == 0)
        return;
    index = std::min(index, total - 1);
    const bool moved = index != at;
    at = index;
    showSelected(animate);
    if (moved && onMove)
        onMove(at);
}

// The ends swallow left and right, or the room next door would take them.
bool LibraryGrid::step(int columns, int rows) {
    if (total == 0)
        return rows == 0;
    if (columns != 0) {
        const size_t column = at % kColumns;
        if (columns < 0 ? column > 0 : column + 1 < kColumns && at + 1 < total)
            select(at + columns);
        return true;
    }
    if (rows < 0) {
        if (at < kColumns)
            return false;
        select(at - kColumns);
        return true;
    }
    if (at / kColumns + 1 >= rowsOf(total))
        return false;
    // Under a short last row: its last card.
    select(std::min(at + kColumns, total - 1));
    return true;
}

std::pair<size_t, size_t> LibraryGrid::nearby() const {
    const size_t firstRow = (size_t)std::max(0.0f, std::floor(scroll / kRowHeight));
    const size_t lastRow = (size_t)std::ceil((scroll + kBottom - kTop) / kRowHeight);
    const size_t first = (firstRow > kRowsAround ? firstRow - kRowsAround : 0) * kColumns;
    return {std::min(first, total), std::min(total, (lastRow + kRowsAround) * kColumns)};
}

LibraryGrid::Shown& LibraryGrid::shownAt(size_t index) {
    const auto found = cards.find(index);
    if (found != cards.end())
        return found->second;
    Shown& shown = cards[index];
    shown.card = card(index);
    return shown;
}

bool LibraryGrid::ready() {
    const auto [first, last] = nearby();
    for (size_t i = first; i < last && card; i++) {
        const GridCard& shown = shownAt(i).card;
        if (shown.cover.empty())
            continue;
        const auto found = covers.find(shown.key);
        if (found == covers.end()) {
            // Not on the screen before: ready when its texture is kept from a page back.
            const bool keptHere = std::any_of(kept.begin(), kept.end(), [&shown](const Kept& gone) {
                return gone.key == shown.key && gone.cover.path == shown.cover;
            });
            if (!keptHere)
                return false;
            continue;
        }
        if (found->second.path != shown.cover || found->second.state == Cover::State::Unread ||
            found->second.state == Cover::State::Reading)
            return false;
    }
    return true;
}

void LibraryGrid::tap(float x, float y) {
    Application::giveFocus(this);
    const float inX = x - getX() - kLeft, inY = y - getY() - kTop + scroll;
    if (total == 0 || inX < 0 || inY < 0 || y - getY() < kTop || y - getY() > kBottom)
        return;
    const size_t column = (size_t)(inX / (kCardWidth + kGap)), row = (size_t)(inY / kRowHeight);
    const size_t index = row * kColumns + column;
    if (column >= kColumns || index >= total || std::fmod(inX, kCardWidth + kGap) > kCardWidth)
        return;
    // As in every list: a touch selects, a touch on the selected one opens.
    if (index != at)
        select(index);
    else if (onPick)
        onPick(index);
}

void LibraryGrid::drag(const PanGestureStatus& status) {
    dragging = status.state == GestureState::START || status.state == GestureState::STAY;
    if (total == 0 || (!dragging && status.state != GestureState::END))
        return;
    // The delta is where the finger was minus where it is: the cards go
    // with it, and coast on when it lets go.
    goal = scroll = std::clamp(scroll + status.delta.y, 0.0f, lastScroll());
    speed = 0;
    if (dragging)
        return;
    goal = std::clamp(scroll + status.acceleration.distance.y, 0.0f, lastScroll());
    // The selected card stays on the screen, in its column.
    size_t row = at / kColumns;
    const size_t column = at % kColumns;
    while (row + 1 < rowsOf(total) && row * kRowHeight < goal)
        row++;
    while (row > 0 && (row + 1) * kRowHeight > goal + (kBottom - kTop))
        row--;
    const size_t next = std::min(row * kColumns + column, total - 1);
    if (next != at) {
        at = next;
        if (onMove)
            onMove(at);
    }
}

void LibraryGrid::read(const std::string& key, Cover& cover) {
    cover.state = Cover::State::Reading;
    const unsigned wanted = cover.ticket->fetch_add(1) + 1;
    const int width = (int)(kCardWidth * Application::windowScale), height = (int)(kCoverHeight * Application::windowScale);
    std::shared_ptr<bool> token = alive;
    reader.async([this, token, key, ticket = cover.ticket, wanted, path = cover.path, width, height] {
        const DecodedImage image = decodeIfWanted(ticket, wanted, path, width, height);
        brls::sync([this, token, key, ticket, wanted, image] {
            // The ticket moves on before its cover goes away. The texture is made in draw(), a few a frame.
            if (!*token || ticket->load() != wanted)
                return;
            uploads.push_back({key, ticket, wanted, image});
        });
    });
}

void LibraryGrid::draw(NVGcontext* vg, float x, float y, float width, float height, Style style, FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.05f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    if (!dragging) {
        look::spring(scroll, speed, goal, 90, dt);
        if (std::fabs(scroll - goal) < 0.5f)
            scroll = goal;
    }
    frame++;

    // The decoded covers that came: a few textures a frame, so a page of 48 does not stall one frame.
    for (size_t made = 0; made < kUploadsPerFrame && !uploads.empty(); made++) {
        Upload upload = std::move(uploads.front());
        uploads.pop_front();
        const auto found = covers.find(upload.key);
        // Asked for again, or dropped, since it was decoded: its pixels go.
        if (upload.ticket->load() != upload.wanted || found == covers.end() || found->second.ticket != upload.ticket)
            continue;
        Cover& cover = found->second;
        cover.texture = upload.image.pixels
                            ? nvgCreateImageRGBA(Application::getNVGContext(), upload.image.width, upload.image.height,
                                                 0, upload.image.pixels.get())
                            : 0;
        cover.width = upload.image.width;
        cover.height = upload.image.height;
        cover.state = cover.texture > 0 ? Cover::State::Shown : Cover::State::None;
    }

    const look::Colors colors = look::colorsOf(look::current());
    const auto [first, last] = nearby();
    // The cards scrolled far away are asked again if they come back.
    for (auto it = cards.begin(); it != cards.end();)
        it = it->first < first || it->first >= last ? cards.erase(it) : std::next(it);
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y + kTop - kEdge, width, kBottom - kTop + kEdge);
    for (size_t i = first; i < last && card; i++) {
        Shown& words = shownAt(i);
        const GridCard& shown = words.card;
        Cover& cover = coverOf(shown);
        cover.seen = frame;
        if (cover.path != shown.cover) {
            drop(cover);
            cover.path = shown.cover;
        }
        if (cover.state == Cover::State::Unread && !cover.path.empty())
            read(shown.key, cover);

        const float cx = x + kLeft + (i % kColumns) * (kCardWidth + kGap);
        const float cy = y + kTop + (i / kColumns) * kRowHeight - scroll;
        if (cy + kRowHeight < y + kTop - kEdge || cy > y + kBottom)
            continue;
        const bool on = i == at;
        if (!words.measured) {
            words.measured = true;
            if (!shown.badge.empty()) {
                words.badge = look::elided(vg, shown.badge, kBadgeSize, look::boldFont(), kCardWidth - 28);
                words.badgeWidth = look::measure(vg, words.badge, kBadgeSize, look::boldFont()) + 18;
            }
            if (!shown.sources.empty()) {
                words.sources = look::elided(vg, shown.sources, kBadgeSize, look::textFont(), kCardWidth - 28);
                words.sourcesWidth = look::measure(vg, words.sources, kBadgeSize, look::textFont()) + 14;
            }
        }
        if (on)
            look::rect(vg, cx - 5, cy - 5, kCardWidth + 10, kCoverHeight + 10, a(colors.ink));
        else
            look::rect(vg, cx + 6, cy + 6, kCardWidth, kCoverHeight, a(colors.floor));
        if (cover.texture > 0) {
            look::picture(vg, cover.texture, cover.width, cover.height, cx, cy, kCardWidth, kCoverHeight, getAlpha());
        } else {
            // No cover: a plain card with the title.
            look::rect(vg, cx, cy, kCardWidth, kCoverHeight, a(colors.letters));
            if (words.lines.empty())
                words.lines = look::wrapped(vg, shown.title, 24, look::titleFont(), kCardWidth - 24, 5);
            const std::vector<std::string>& lines = words.lines;
            for (size_t line = 0; line < lines.size(); line++)
                look::text(vg, lines[line], cx + 12, cy + kCoverHeight - 14 - (lines.size() - 1 - line) * 25, 24,
                           look::titleFont(), a(colors.ink));
        }
        if (shown.dim)
            look::rect(vg, cx, cy, kCardWidth, kCoverHeight, a(look::fade(colors.wall, 0.62f)));
        // The badge is the small mark of the state, in the corner of the cover: the name is not under it.
        if (!words.badge.empty()) {
            look::rect(vg, cx + 6, cy + 6, words.badgeWidth, 30, a(colors.ink));
            look::text(vg, words.badge, cx + 15, cy + 28, kBadgeSize, look::boldFont(), a(colors.wall));
        }
        if (!words.sources.empty()) {
            const float sx = cx + kCardWidth - 6 - words.sourcesWidth, sy = cy + kCoverHeight - 34;
            look::rect(vg, sx, sy, words.sourcesWidth, 28, a(look::fade(colors.wall, 0.85f)));
            look::text(vg, words.sources, sx + 7, sy + 21, kBadgeSize, look::textFont(), a(colors.ink));
        }
    }
    nvgRestore(vg);

    // Away from the screen: nothing left to decode. Its texture is kept for a page back, up to a page.
    for (auto it = covers.begin(); it != covers.end();) {
        if (it->second.seen == frame) {
            ++it;
            continue;
        }
        keep(it->first, it->second);
        it = covers.erase(it);
    }

    // Where the screen is in the whole list.
    const float hidden = lastScroll();
    if (hidden > 0) {
        const float room = kBottom - kTop, bar = std::max(24.0f, room * room / (room + hidden));
        look::rect(vg, x + look::kWidth - 34, y + kTop + (room - bar) * scroll / hidden, 4, bar,
                   a(look::fade(colors.ink, 0.6f)));
    }
    Box::draw(vg, x, y, width, height, style, ctx);
}
