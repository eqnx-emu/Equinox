//
//  download_sheet.cpp
//  Equinox
//

#include "download_sheet.hpp"

#if defined(EQX_EMU_UI)

#include "LibraryCatalog.hpp"
#include "Settings.hpp"
#include "install_service.hpp"
#include "look.hpp"
#include "room_frame.hpp"
#include "seeding.hpp"
#include "torrent_rows.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#if defined(PLATFORM_SWITCH)
#include <malloc.h>
extern "C" char* fake_heap_start;
extern "C" char* fake_heap_end;
#endif

using namespace brls;
using namespace brls::literals;

namespace {

constexpr float kPanelWidth = 720, kPanelLeft = look::kWidth - kPanelWidth, kPad = 32;
constexpr float kInner = kPanelWidth - 2 * kPad;
constexpr float kRow = 40, kListTop = 124, kGoHeight = 52, kGoTop = look::kFloor - 18 - kGoHeight;
constexpr float kDiskLabel = 30, kNote = 56, kWarn = 28;
// Everything above the button scrolls as one: the title, the files, how and
// where it installs. Only the button stays.
constexpr float kAreaBottom = kGoTop - 12;
constexpr float kBox = 22;
constexpr Time kPollUsec = 250000, kListedUsec = 600000;
constexpr float kSeconds = 0.25f;
const std::string kBetween = "  ·  ";

DownloadSheet* openSheet = nullptr;

void say(const std::string& message) {
    auto* dialog = new Dialog(message);
    dialog->addButton("hints/ok"_i18n, [] {});
    dialog->open();
}

std::string placeName(library::Where where) {
    return where == library::Where::Card ? "torrents/install/sd"_i18n : "torrents/install/internal"_i18n;
}

// What the rest of the queue will still write on the card.
uint64_t committedBut(const std::string& id) {
    uint64_t bytes = 0;
    for (const TorrentStatus& torrent : TorrentService::instance().snapshot()) {
        if (torrent.id == id || torrent.state == TorrentState::Done || torrent.state == TorrentState::Failed)
            continue;
        bytes += torrent.bytesTotal > torrent.bytesDone ? torrent.bytesTotal - torrent.bytesDone : 0;
    }
    return bytes;
}

// What malloc can still give. False when nobody says: on a PC, where
// EQX_FREE_RAM makes it up (in MB), to try the screens.
bool readFreeMemory(uint64_t& bytes) {
#if defined(PLATFORM_SWITCH)
    // The heap is taken whole at start.
    bytes = static_cast<uint64_t>(fake_heap_end - fake_heap_start) - mallinfo().uordblks;
    return true;
#else
    const char* made = std::getenv("EQX_FREE_RAM");
    if (made)
        bytes = std::strtoull(made, nullptr, 10) * 1000 * 1000;
    return made != nullptr;
#endif
}

// What installing as it downloads takes beside what runs already: the piece
// buffers and the bytes held for the installer (one budget), the installer,
// and room for the rest of the app to keep going.
constexpr uint64_t kStreamMemory =
    TorrentService::kPieceMemory + TorrentService::kInstallerMemory + 64 * 1024 * 1024;

}  // namespace

bool readInstallSpace(library::Space& space) {
    space = library::Space{};
    bool known = InstallService::instance().freeSpace(InstallTarget::SdCard, space.card);
#if defined(PLATFORM_SWITCH)
    // On a PC there is one disk: no internal memory to install on.
    space.hasInternal = InstallService::instance().freeSpace(InstallTarget::Internal, space.internal);
#else
    // Made up, to try the screens on a PC. EQX_INTERNAL_FREE: its free space, in MB.
    if (const char* made = std::getenv("EQX_INTERNAL_FREE")) {
        space.hasInternal = true;
        space.internal = std::strtoull(made, nullptr, 10) * 1000 * 1000;
    }
#endif
    return known;
}

// MARK: - Opening

void DownloadSheet::openMagnet(const std::string& title, const std::string& magnet) {
    if (openSheet)
        return;
    const std::string id = TorrentService::magnetId(magnet);
    const TorrentRefusal refusal =
        TorrentService::instance().submitMagnet(magnet, TorrentService::downloadsFolder(), title, true);
    if (refusal != TorrentRefusal::None) {
        say(torrentRefusalText(refusal));
        return;
    }
    Application::pushActivity(new Activity(new DownloadSheet(title, id, true)), TransitionAnimation::FADE);
}

void DownloadSheet::openTorrent(const std::string& path) {
    if (openSheet)
        return;
    TorrentInfo info;
    const TorrentRefusal refusal = TorrentService::inspect(path, info);
    if (refusal != TorrentRefusal::None) {
        say(torrentRefusalText(refusal, info.pieceLength));
        return;
    }
    auto* sheet = new DownloadSheet(library::cleanTitle(info.name), info.id, false);
    sheet->torrentPath = path;
    sheet->ready(std::move(info));
    Application::pushActivity(new Activity(sheet), TransitionAnimation::FADE);
}

void DownloadSheet::openQueued(const std::string& id) {
    if (openSheet)
        return;
    for (const TorrentStatus& torrent : TorrentService::instance().snapshot())
        if (torrent.id == id) {
            Application::pushActivity(
                new Activity(new DownloadSheet(library::cleanTitle(torrent.name), id, false)),
                TransitionAnimation::FADE);
            return;
        }
}

bool DownloadSheet::deciding(const std::string& id) { return openSheet && openSheet->id == id; }

DownloadSheet::DownloadSheet(const std::string& title, const std::string& id, bool mine)
    : Box(Axis::ROW), title(title), id(id), mine(mine) {
    openSheet = this;
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    addView(new RoomHints());

    registerAction("hints/ok"_i18n, BUTTON_A, [this](View*) {
        if (cursor < slots())
            act(placeOf(cursor));
        return true;
    });
    registerAction("common/cancel"_i18n, BUTTON_B, [this](View*) {
        close();
        return true;
    }, false, false, SOUND_BACK);
    registerAction("catalog/download"_i18n, BUTTON_X, [this](View*) {
        confirm();
        return true;
    });
    registerAction("download/all"_i18n, BUTTON_Y, [this](View*) {
        toggleAll();
        return true;
    });
    const auto go = [this](ControllerButton button, int by) {
        registerAction("", button, [this, by](View*) {
            move(by);
            return true;
        }, true, true, SOUND_FOCUS_CHANGE);
    };
    go(BUTTON_NAV_UP, -1);
    go(BUTTON_NAV_DOWN, 1);
    // A page of files at a time.
    go(BUTTON_LB, -6);
    go(BUTTON_RB, 6);
    // Nothing leaves the sheet sideways.
    for (const ControllerButton button : {BUTTON_NAV_LEFT, BUTTON_NAV_RIGHT})
        registerAction("", button, [](View*) { return true; }, true, false, SOUND_NONE);

    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            tap(status.position.x - getX(), status.position.y - getY());
    }));
    // The sheet goes with the finger, and keeps going a little after it.
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            const Layout at = layout();
            const float y = status.position.y - getY();
            const Time now = getCPUTimeUsec();
            if (status.state == GestureState::START) {
                panning = phase == Phase::Ready && status.startPosition.x - getX() >= kPanelLeft &&
                          status.startPosition.y - getY() < kAreaBottom && at.end > kAreaBottom;
                velocity = 0;
            } else if (panning) {
                const float moved = y - lastY, seconds = std::max(0.004f, (now - lastPan) / 1e6f);
                scroll -= moved;
                velocity = 0.5f * velocity + 0.5f * (-moved / seconds);
            }
            if (status.state == GestureState::END)
                panning = false;
            lastY = y;
            lastPan = now;
        },
        PanAxis::VERTICAL));

    openedAt = fetchSince = getCPUTimeUsec();
    stream = Settings::instance().install_while_downloading();
    spaceKnown = readInstallSpace(space);
    committed = committedBut(id);
    hints();
}

DownloadSheet::~DownloadSheet() {
    if (openSheet == this)
        openSheet = nullptr;
}

// MARK: - What it knows

// A link: how its file list is doing, a few times a second.
void DownloadSheet::poll() {
    polledAt = getCPUTimeUsec();
    if (phase == Phase::Ready || !torrentPath.empty() || closing)
        return;
    const std::vector<TorrentStatus> queue = TorrentService::instance().snapshot();
    const auto found = std::find_if(queue.begin(), queue.end(), [this](const auto& t) { return t.id == id; });
    if (found == queue.end() ||
        (found->state != TorrentState::FetchingInfo && found->state != TorrentState::Failed &&
         found->state != TorrentState::Choosing)) {
        // Taken out of the queue, or started, somewhere else: nothing to ask here.
        decided = true;
        close();
        return;
    }
    if (found->state == TorrentState::FetchingInfo) {
        if (phase != Phase::Fetching) {
            phase = Phase::Fetching;
            fetchSince = getCPUTimeUsec();
            hints();
        }
    } else if (found->state == TorrentState::Failed) {
        if (phase != Phase::Failed) {
            phase = Phase::Failed;
            error = found->why != TorrentRefusal::None ? torrentRefusalText(found->why, found->pieceLength)
                                                       : found->error;
            cursor = 0;
            hints();
        }
    } else {
        TorrentInfo next;
        if (TorrentService::instance().pendingFiles(id, next))
            ready(std::move(next));
    }
}

void DownloadSheet::ready(TorrentInfo next) {
    info = std::move(next);
    files.clear();
    files.reserve(info.files.size());
    for (const TorrentFile& file : info.files)
        files.push_back({file.size, InstallService::installable(file.path)});
    on.assign(files.size(), true);
    phase = Phase::Ready;
    scroll = velocity = 0;
    count();
    // On the button: A downloads everything, as it comes. Not the A that was
    // pressed while the list was awaited: see confirm.
    cursor = slots() - 1;
    listedAt = getCPUTimeUsec();
    hints();
}

void DownloadSheet::count() {
    // The disks come and go with the packages: the cursor stays on its row.
    const Place was = placeOf(cursor);
    picked = library::pickedOf(files, on);
    disks = spaceKnown ? library::disksFor(picked, committed, space, streaming()) : library::Disks{};
    if (!spaceKnown)
        disks.download = true;
    const size_t count = slots();
    cursor = std::min(cursor, count - 1);
    for (size_t slot = 0; slot < count; slot++) {
        const Place place = placeOf(slot);
        if (place.slot == was.slot && place.file == was.file)
            cursor = slot;
    }
    show(cursor);
}

void DownloadSheet::hints() {
    const bool listed = phase == Phase::Ready;
    setActionAvailable(BUTTON_A, phase != Phase::Fetching);
    setActionAvailable(BUTTON_X, listed && picked.files > 0);
    setActionAvailable(BUTTON_Y, listed && files.size() > 1);
    updateActionHint(BUTTON_Y, picked.files == files.size() ? "download/none"_i18n : "download/all"_i18n);
    Application::getGlobalHintsUpdateEvent()->fire();
}

// MARK: - Where things are

// From the top of the sheet, before it scrolls: the parts one under the other.
DownloadSheet::Layout DownloadSheet::layout() const {
    Layout at;
    at.goTop = kGoTop;
    at.listTop = kListTop;
    at.listRows = phase == Phase::Ready ? files.size() + (files.size() > 1 ? 1 : 0) : 0;
    at.modeRows = phase == Phase::Ready && picked.packages > 0 ? 2 : 0;
    at.diskRows = disks.asked ? 1 + (space.hasInternal ? 1 : 0) : 0;
    const bool note = !disks.asked && (!disks.download || (picked.files > 0 && picked.packages == 0));
    const float under = at.diskRows ? kDiskLabel + at.diskRows * kRow : note ? kNote : 0;
    at.listBottom = at.listTop + at.listRows * kRow;
    at.modeTop = at.listBottom + 8;
    at.diskTop = at.modeTop + (at.modeRows ? at.modeRows * kRow + (streaming() ? kWarn : 0) + 8 : 0);
    at.end = at.diskTop + under + 12;
    return at;
}

size_t DownloadSheet::slots() const {
    if (phase == Phase::Fetching)
        return 1;
    if (phase == Phase::Failed)
        return 1;
    const Layout at = layout();
    return at.listRows + at.modeRows + at.diskRows + 1;
}

DownloadSheet::Place DownloadSheet::placeOf(size_t slot) const {
    if (phase == Phase::Fetching)
        return {};
    if (phase == Phase::Failed)
        return {mine || torrentPath.empty() ? Slot::Retry : Slot::None, 0};
    const Layout at = layout();
    const size_t head = files.size() > 1 ? 1 : 0;
    if (slot < head)
        return {Slot::All, 0};
    if (slot < at.listRows)
        return {Slot::File, slot - head};
    slot -= at.listRows;
    if (slot < at.modeRows)
        return {slot == 0 ? Slot::Stream : Slot::After, 0};
    slot -= at.modeRows;
    if (slot < at.diskRows)
        return {slot == 0 ? Slot::Card : Slot::Internal, 0};
    return {Slot::Go, 0};
}

// The row under the cursor stays on the screen; the button is always there.
void DownloadSheet::show(size_t slot) {
    const Layout at = layout();
    float top = 0, bottom = 0;
    if (slot < at.listRows) {
        // The first row brings the title and the summary back with it.
        top = slot == 0 ? 0 : at.listTop + slot * kRow;
        bottom = at.listTop + (slot + 1) * kRow;
    } else if (slot < at.listRows + at.modeRows) {
        const size_t i = slot - at.listRows;
        top = at.modeTop + i * kRow;
        bottom = top + kRow + (i + 1 == at.modeRows && streaming() ? kWarn : 0);
    } else if (slot < at.listRows + at.modeRows + at.diskRows) {
        const size_t i = slot - at.listRows - at.modeRows;
        // The first one with its label.
        top = at.diskTop + (i == 0 ? 0 : kDiskLabel + i * kRow);
        bottom = at.diskTop + kDiskLabel + (i + 1) * kRow;
    } else {
        return;
    }
    velocity = 0;
    scroll = std::clamp(scroll, bottom - kAreaBottom, top);
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, at.end - kAreaBottom));
}

void DownloadSheet::move(int by) {
    const size_t count = slots(), listRows = layout().listRows;
    size_t next = by < 0 ? cursor - std::min<size_t>(cursor, -by) : std::min(count - 1, cursor + by);
    // A page turned inside the list stops at its last row before it leaves it.
    if (std::abs(by) > 1 && cursor < listRows && next >= listRows && cursor + 1 < listRows)
        next = listRows - 1;
    cursor = next;
    show(cursor);
}

// MARK: - Doing

void DownloadSheet::act(Place place) {
    switch (place.slot) {
    case Slot::All:
        toggleAll();
        break;
    case Slot::File:
        on[place.file] = !on[place.file];
        count();
        hints();
        break;
    case Slot::Stream:
    case Slot::After:
        // The disks follow: the card holds less of it as it installs.
        stream = place.slot == Slot::Stream;
        count();
        hints();
        break;
    case Slot::Card:
    case Slot::Internal: {
        const bool card = place.slot == Slot::Card;
        if (card ? disks.card : disks.internal)
            wanted = card ? library::Where::Card : library::Where::Internal;
        break;
    }
    case Slot::Go:
        confirm();
        break;
    case Slot::Retry:
        TorrentService::instance().resume(id);
        phase = Phase::Fetching;
        fetchSince = getCPUTimeUsec();
        hints();
        break;
    case Slot::None:
        break;
    }
}

void DownloadSheet::toggleAll() {
    if (phase != Phase::Ready || files.size() < 2)
        return;
    on.assign(files.size(), picked.files != files.size());
    count();
    hints();
}

// The place first, then the files: with them the torrent starts.
void DownloadSheet::confirm() {
    if (phase != Phase::Ready || picked.files == 0 || closing)
        return;
    // The list has only just come: this press was not for it.
    if (getCPUTimeUsec() - listedAt < kListedUsec)
        return;
    library::Where place = wanted;
    // Installed as it comes, it needs a place that takes it now (when the
    // console says what is free).
    if (streaming() && spaceKnown && !library::placeFor(disks, wanted, place))
        return;
    if (streaming()) {
        uint64_t free = 0;
        if (readFreeMemory(free) && free < kStreamMemory) {
            auto* dialog = new Dialog(brls::getStr("download/no_memory", torrentSizeText(kStreamMemory),
                                                   torrentSizeText(free)));
            dialog->addButton("common/cancel"_i18n, [] {});
            dialog->addButton("download/after"_i18n, [this] { submit(false); });
            dialog->open();
            return;
        }
    }
    submit(streaming());
}

// Nothing is shared before the user knows it would be.
void DownloadSheet::submit(bool streamed) {
    if (closing)
        return;
    seeding::beforeTorrent([this, streamed] { start(streamed); });
}

void DownloadSheet::start(bool streamed) {
    if (closing || phase != Phase::Ready)
        return;
    std::vector<uint32_t> chosen;
    if (picked.files != files.size())
        for (size_t i = 0; i < on.size(); i++)
            if (on[i])
                chosen.push_back(static_cast<uint32_t>(i));
    // The place said for the mode it goes with: the card takes less as it installs.
    const library::Disks said = spaceKnown ? library::disksFor(picked, committed, space, streamed) : disks;
    library::Where place = wanted;
    const TorrentInstall install = !library::placeFor(said, wanted, place) ? TorrentInstall::Unset
                                   : place == library::Where::Internal    ? TorrentInstall::Internal
                                                                          : TorrentInstall::SdCard;
    TorrentService& service = TorrentService::instance();
    TorrentRefusal refusal;
    if (!torrentPath.empty()) {
        refusal = service.submitTorrentFile(torrentPath, TorrentService::downloadsFolder(), chosen, install, streamed);
    } else {
        service.setInstall(id, install);
        refusal = service.chooseFiles(id, chosen, streamed);
    }
    if (refusal != TorrentRefusal::None) {
        say(torrentRefusalText(refusal));
        return;
    }
    decided = true;
    Application::notify(brls::getStr(torrentPath.empty() ? "catalog/queued" : "torrents/added", title));
    close();
}

void DownloadSheet::close() {
    if (closing)
        return;
    closing = true;
    // Asked for here and not wanted after all: out of the queue.
    if (mine && !decided) {
        TorrentService::instance().cancel(id);
        mine = false;  // once: the same link may be asked for again while this one leaves
    }
    // Not in the middle of a frame, and not whatever came on top meanwhile:
    // then the next frame asks again.
    brls::sync([self = this] {
        if (openSheet != self)
            return;
        const std::vector<Activity*> stack = Application::getActivitiesStack();
        if (stack.empty() || stack.back()->getContentView() != self) {
            self->closing = false;
            self->leaving = true;
        } else
            Application::popActivity(TransitionAnimation::FADE);
    });
}

void DownloadSheet::tap(float x, float y) {
    if (y >= look::kFloor)
        return;
    if (x < kPanelLeft) {
        close();
        return;
    }
    const Layout at = layout();
    if (phase == Phase::Failed) {
        if (y >= at.goTop && y < at.goTop + kGoHeight)
            act(placeOf(0));
        return;
    }
    if (phase != Phase::Ready)
        return;
    velocity = 0;
    size_t slot = slots();
    // Above the button the rows are where the sheet scrolled them.
    const float in = y + scroll;
    if (y >= at.goTop && y < at.goTop + kGoHeight) {
        slot = slots() - 1;
    } else if (y >= kAreaBottom) {
    } else if (in >= at.listTop && in < at.listBottom) {
        slot = static_cast<size_t>((in - at.listTop) / kRow);
    } else if (at.modeRows && in >= at.modeTop && in < at.modeTop + at.modeRows * kRow) {
        slot = at.listRows + static_cast<size_t>((in - at.modeTop) / kRow);
    } else if (at.diskRows && in >= at.diskTop + kDiskLabel && in < at.diskTop + kDiskLabel + at.diskRows * kRow) {
        slot = at.listRows + at.modeRows + static_cast<size_t>((in - at.diskTop - kDiskLabel) / kRow);
    }
    if (slot >= slots())
        return;
    // A touch goes to the row and does what A does there, at once.
    cursor = slot;
    act(placeOf(slot));
}

// MARK: - Drawing

void DownloadSheet::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                         FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    if (leaving) {
        leaving = false;
        close();
    }
    if (now - polledAt > kPollUsec)
        poll();
    const Layout at = layout();
    // The list keeps going after the finger left it, and stops at its ends.
    if (!panning && velocity != 0) {
        scroll += velocity * dt;
        velocity *= std::exp(-4.0f * dt);
        if (std::fabs(velocity) < 8)
            velocity = 0;
    }
    const float most = phase == Phase::Ready ? std::max(0.0f, at.end - kAreaBottom) : 0.0f;
    if (scroll < 0 || scroll > most)
        velocity = 0;
    scroll = std::clamp(scroll, 0.0f, most);

    const float in = Settings::instance().reduce_motion()
                         ? 1
                         : look::easeOut(std::min(1.0f, (now - openedAt) / 1e6f / kSeconds));
    const look::Colors colors = look::colorsOf(look::current());
    const NVGcolor ink = colors.ink;
    look::rect(vg, x, y, width, look::kFloor, a(nvgRGBAf(0, 0, 0, 0.55f * in)));
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y + look::kFloor, width, height - look::kFloor);
    nvgGlobalAlpha(vg, getAlpha());
    look::drawRoom(vg, look::current(), x, y);
    nvgRestore(vg);

    const float panel = x + kPanelLeft + (1 - in) * kPanelWidth, left = panel + kPad;
    look::rect(vg, panel - 8, y, 8, look::kFloor, a(nvgRGBAf(0, 0, 0, 0.25f)));
    look::rect(vg, panel, y, kPanelWidth * 2, look::kFloor, a(colors.wall));
    // Over the button, the part that scrolls; `sy` is its top as scrolled.
    const float sy = y - scroll;
    nvgSave(vg);
    nvgIntersectScissor(vg, panel, y, kPanelWidth, kAreaBottom);
    look::text(vg, look::elided(vg, title, 34, look::titleFont(), kInner), left, sy + 64, 34, look::titleFont(), a(ink));

    // A button: the label on the ink, and a frame around it under the cursor. It does not scroll.
    const auto button = [&](const std::string& label, float top, bool enabled, bool here) {
        if (here) {
            look::rect(vg, left - 6, y + top - 6, kInner + 12, kGoHeight + 12, a(ink));
            look::rect(vg, left - 3, y + top - 3, kInner + 6, kGoHeight + 6, a(colors.wall));
        }
        look::rect(vg, left, y + top, kInner, kGoHeight, a(look::fade(ink, enabled ? 1.0f : 0.3f)));
        look::text(vg, look::elided(vg, label, 24, look::boldFont(), kInner - 32), left + kInner / 2, y + top + 35, 24,
                   look::boldFont(), a(colors.wall), NVG_ALIGN_CENTER);
    };
    // A row with its box: filled when it is on.
    const auto box = [&](float top, bool filled, bool enabled) {
        const NVGcolor c = look::fade(ink, enabled ? 1.0f : 0.4f);
        const float by = sy + top + (kRow - kBox) / 2;
        look::rect(vg, left + 8, by, kBox, kBox, a(c));
        look::rect(vg, left + 10, by + 2, kBox - 4, kBox - 4, a(colors.wall));
        if (filled)
            look::rect(vg, left + 13, by + 5, kBox - 10, kBox - 10, a(c));
    };
    const auto line = [&](float top, const std::string& name, const std::string& value, bool enabled, bool here) {
        if (here)
            look::rect(vg, left, sy + top, kInner, kRow, a(look::fade(ink, 0.18f)));
        const NVGcolor c = look::fade(ink, enabled ? 1.0f : 0.45f);
        const float valueWidth = value.empty() ? 0 : look::measure(vg, value, 20, look::textFont()) + 16;
        look::text(vg, look::elided(vg, name, 22, look::textFont(), kInner - 48 - valueWidth - 8), left + 44,
                   sy + top + 28, 22, look::textFont(), a(c));
        if (!value.empty())
            look::text(vg, value, left + kInner - 8, sy + top + 27, 20, look::textFont(), a(look::fade(c, 0.85f)),
                       NVG_ALIGN_RIGHT);
    };

    if (phase == Phase::Fetching) {
        look::text(vg, "download/fetching"_i18n, left, y + 250, 26, look::boldFont(), a(ink));
        // "B cancels" is for the one the sheet queued itself.
        if (mine)
            look::text(vg, look::elided(vg, "download/fetching_sub"_i18n, 20, look::textFont(), kInner), left, y + 286,
                       20, look::textFont(), a(look::fade(ink, 0.85f)));
        const float part =
            std::min(1.0f, (now - fetchSince) / 1000.0f / static_cast<float>(TorrentService::kMetadataTimeoutMs));
        look::rect(vg, left, y + 312, kInner, 8, a(look::fade(ink, 0.25f)));
        look::rect(vg, left, y + 312, kInner * part, 8, a(ink));
        nvgRestore(vg);
    } else if (phase == Phase::Failed) {
        float lineY = y + 230;
        for (const std::string& text : look::wrapped(vg, error, 24, look::textFont(), kInner, 6)) {
            look::text(vg, text, left, lineY, 24, look::textFont(), a(ink));
            lineY += 34;
        }
        nvgRestore(vg);
        if (placeOf(0).slot == Slot::Retry)
            button("download/retry"_i18n, at.goTop, true, true);
    } else {
        const std::string summary = (files.size() > 1 ? brls::getStr("download/summary", picked.files, files.size())
                                                      : brls::getStr("download/one"))
                                    + kBetween + torrentSizeText(picked.bytes);
        look::text(vg, look::elided(vg, summary, 20, look::boldFont(), kInner), left, sy + 98, 20, look::boldFont(),
                   a(look::fade(ink, 0.9f)));

        // Only the rows on the screen are drawn: a torrent may have a thousand files.
        const size_t head = files.size() > 1 ? 1 : 0;
        const size_t first = static_cast<size_t>(std::max(0.0f, scroll - at.listTop) / kRow);
        for (size_t row = first; row < at.listRows; row++) {
            const float top = at.listTop + row * kRow;
            if (top - scroll >= kAreaBottom)
                break;
            if (row < head) {
                const bool all = picked.files == files.size();
                box(top, all, true);
                line(top, all ? "download/none"_i18n : "download/all"_i18n, "", true, cursor == row);
            } else {
                const size_t file = row - head;
                box(top, on[file], true);
                line(top, info.files[file].path, torrentSizeText(info.files[file].size), on[file], cursor == row);
            }
        }

        library::Where place = wanted;
        const bool placed = library::placeFor(disks, wanted, place);
        if (at.modeRows) {
            for (size_t i = 0; i < at.modeRows; i++) {
                const bool streamRow = i == 0;
                const float top = at.modeTop + i * kRow;
                box(top, streamRow == streaming(), true);
                line(top, streamRow ? "download/stream"_i18n : "download/after"_i18n, "", true,
                     cursor == at.listRows + i);
            }
            if (streaming())
                look::text(vg, look::elided(vg, "download/stream_note"_i18n, 19, look::textFont(), kInner), left,
                           sy + at.modeTop + at.modeRows * kRow + 20, 19, look::textFont(), a(look::fade(ink, 0.9f)));
        }
        if (at.diskRows) {
            look::text(vg, "download/install_on"_i18n, left, sy + at.diskTop + 20, 20, look::boldFont(),
                       a(look::fade(ink, 0.9f)));
            for (size_t i = 0; i < at.diskRows; i++) {
                const bool card = i == 0, enabled = card ? disks.card : disks.internal;
                const library::Where where = card ? library::Where::Card : library::Where::Internal;
                const float top = at.diskTop + kDiskLabel + i * kRow;
                const std::string value =
                    enabled ? brls::getStr("torrents/install/free", torrentSizeText(card ? space.card : space.internal))
                            : brls::getStr("download/short",
                                           torrentSizeText(card ? disks.cardMissing : disks.internalMissing));
                box(top, placed && place == where, enabled);
                line(top, placeName(where), value, enabled, cursor == at.listRows + at.modeRows + i);
            }
        } else if (!disks.download || (picked.files > 0 && picked.packages == 0)) {
            const std::string note = !disks.download
                                         ? brls::getStr("download/card_short", torrentSizeText(disks.downloadMissing))
                                         : "download/no_packages"_i18n;
            float lineY = sy + at.diskTop + 20;
            for (const std::string& text : look::wrapped(vg, note, 19, look::textFont(), kInner, 2)) {
                look::text(vg, text, left, lineY, 19, look::textFont(), a(look::fade(ink, 0.9f)));
                lineY += 26;
            }
        }
        nvgRestore(vg);
        // Where the sheet is, along the part that scrolls.
        if (most > 0) {
            const float room = kAreaBottom, bar = std::max(24.0f, room * room / (room + most));
            look::rect(vg, panel + kPanelWidth - 12, y + (room - bar) * scroll / most, 4, bar,
                       a(look::fade(ink, 0.5f)));
        }
        button("catalog/download"_i18n, at.goTop, picked.files > 0 && (!streaming() || !spaceKnown || placed),
               cursor == slots() - 1);
    }
    Box::draw(vg, x, y, width, height, style, ctx);
}

#endif // EQX_EMU_UI
