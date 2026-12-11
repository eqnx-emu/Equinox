//
//  library_view.cpp
//  Equinox
//

#include "library_view.hpp"

#if defined(EQX_EMU_UI)

#include "HttpDownload.hpp"
#include "download_sheet.hpp"
#include "download_service.hpp"
#include "library_files_runner.hpp"
#include "LibraryFilesFetch.hpp"
#include "perf_log.hpp"
#include "Settings.hpp"
#include "SwitchGames.hpp"
#include "LibraryStats.hpp"
#include "emu/LibraryLog.hpp"
#include "emu/PathUtf8.hpp"
#include "home_view.hpp"
#include "install_service.hpp"
#include "look.hpp"
#include "options_sheet.hpp"
#include "room_frame.hpp"
#include "switch_view.hpp"
#include "torrent_rows.hpp"
#include "transfers.hpp"
#include "torrent_service.hpp"
#include "emu/LibraryLog.hpp"

#include <algorithm>
#include <unordered_set>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <system_error>

using namespace brls;
using namespace brls::literals;

namespace {

namespace fs = std::filesystem;

// A catalog of kMaxBytes takes its time on a slow line.
constexpr long kCatalogTimeout = 300, kImageTimeout = 20;
// A cover of the page that is waited for: one that takes longer is a plain card.
constexpr long kCoverTimeout = 10;
// Stopped on a game this long: its pictures are fetched, first. As the list's rows settle.
constexpr int kFocusSettleMs = 350;
// The covers already on the card are read and decoded in less than this: nothing is said for them.
constexpr auto kWaitQuietly = std::chrono::milliseconds(300);
// "Loading covers" says no more after this; the covers still come.
constexpr auto kNoteFor = std::chrono::seconds(6);
constexpr auto kRefreshEvery = std::chrono::milliseconds(250);
constexpr auto kConsoleEvery = std::chrono::seconds(2);
const std::string kBetween = "  ·  ";
constexpr float kLeft = 64, kTopLine = 112, kFootLine = 706;
constexpr float kListTopWidth = 536;  // up to the details
constexpr float kStatusGap = 24;      // between the count and the updating status at the end of its line
// The empty library: its first action sits at 190 (the list's middle is 372), and its text starts
// 136 down, under the second action, 27 a line, 560 wide.
constexpr float kEmptyRaise = 182, kNoteTop = 326, kNoteLine = 27, kNoteWidth = 560;
// Games to a page: eight rows of the grid, fifty of the list.
constexpr size_t kGridPage = 8 * LibraryGrid::kColumns, kListPage = 50;

// The sheet: 45% of the screen, the room's details drawn smaller in it.
constexpr float kPanelWidth = 576, kPanelLeft = look::kWidth - kPanelWidth, kPanelPad = 32;
constexpr float kDetailsLeft = 616, kDetailsWidth = 600, kDetailsTop = 112;  // as room_details.cpp places them
constexpr float kSheetScale = (kPanelWidth - 2 * kPanelPad) / kDetailsWidth;
constexpr float kSheetTop = 112;
// The text of the details ends a little over the floor, in the details' own measures.
constexpr float kSheetTextBottom = (look::kFloor - 14 - kSheetTop) / kSheetScale + kDetailsTop;
constexpr float kSheetSeconds = 0.25f;
constexpr Time kSheetReadUsec = 250000;

LibrarySheet* openSheet = nullptr;
// A second tap while the sheet fades would pop it twice.
bool sheetClosing = false;

// The pictures kept are counted again each time this much was downloaded.
constexpr uint64_t kTrimEvery = 32ull * 1024 * 1024;
std::atomic<uint64_t> fetchedSinceTrim{0};
std::atomic<unsigned> partNumber{0};

std::string join(const std::vector<std::string>& parts, const std::string& between) {
    std::string out;
    for (const std::string& part : parts)
        out += (out.empty() ? "" : between) + part;
    return out;
}

void add(std::string& line, const std::string& part) {
    if (!part.empty())
        line += (line.empty() ? "" : kBetween) + part;
}

// "Downloading 43%  ·  Loading details…": either alone when the other is empty.
std::string joined(std::string first, const std::string& second) {
    add(first, second);
    return first;
}

bool contains(const std::vector<std::string>& urls, const std::string& url) {
    return std::find(urls.begin(), urls.end(), url) != urls.end();
}

// "3 days ago": how old the catalog on the screen is.
std::string ageText(std::time_t at) {
    const long long seconds = std::max<long long>(0, static_cast<long long>(std::time(nullptr) - at));
    if (seconds < 60)
        return "catalog/age/now"_i18n;
    if (seconds < 3600)
        return brls::getStr("catalog/age/minutes", seconds / 60);
    if (seconds < 86400)
        return brls::getStr("catalog/age/hours", seconds / 3600);
    return seconds < 2 * 86400 ? "catalog/age/day_one"_i18n : brls::getStr("catalog/age/days", seconds / 86400);
}

std::string problemText(library::Problem problem) {
    switch (problem) {
    case library::Problem::Network:
        return "catalog/problem/network"_i18n;
    case library::Problem::TooLarge:
        return brls::getStr("catalog/problem/too_large", torrentSizeText(library::kMaxBytes));
    case library::Problem::NotJson:
        return "catalog/problem/not_json"_i18n;
    case library::Problem::NotList:
        return "catalog/problem/not_list"_i18n;
    case library::Problem::Unreadable:
        return "catalog/problem/unreadable"_i18n;
    case library::Problem::None:
        break;
    }
    return "";
}

const char* sortKey(library::Sort sort) {
    switch (sort) {
    case library::Sort::TitleAz:
        return "catalog/sort/title_az";
    case library::Sort::TitleZa:
        return "catalog/sort/title_za";
    case library::Sort::YearNew:
        return "catalog/sort/year_new";
    case library::Sort::YearOld:
        return "catalog/sort/year_old";
    case library::Sort::SizeBig:
        return "catalog/sort/size_big";
    case library::Sort::SizeSmall:
        return "catalog/sort/size_small";
    case library::Sort::InstalledLast:
        return "catalog/sort/installed_last";
    case library::Sort::InstalledFirst:
        return "catalog/sort/installed_first";
    case library::Sort::FitsFirst:
        return "catalog/sort/fits_first";
    case library::Sort::SourcesMost:
        return "catalog/sort/sources_most";
    }
    return "catalog/sort/title_az";
}

std::string trimmed(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, last - first + 1);
}

void say(const std::string& message) {
    auto* dialog = new Dialog(message);
    dialog->addButton("hints/ok"_i18n, [] {});
    dialog->open();
}

bool isInside(View* view, View* ancestor) {
    for (View* v = view; v; v = v->hasParent() ? v->getParent() : nullptr)
        if (v == ancestor)
            return true;
    return false;
}

// How far the sheet has come in, 0 to 1: the panel slides in from the right.
float sheetIn(Time openedAt) {
    return Settings::instance().reduce_motion()
               ? 1
               : look::easeOut(std::min(1.0f, (getCPUTimeUsec() - openedAt) / 1e6f / kSheetSeconds));
}

} // namespace

// MARK: - LibrarySheet

void LibrarySheet::open(std::function<Content()> content, std::function<void()> act, std::function<void(int)> step,
                        std::function<void()> shots) {
    Application::pushActivity(
        new Activity(new LibrarySheet(std::move(content), std::move(act), std::move(step), std::move(shots))),
        TransitionAnimation::FADE);
}

bool LibrarySheet::isOpen() { return openSheet && !sheetClosing; }

void LibrarySheet::close(std::function<void()> then) {
    if (!then)
        then = [] {};
    if (!openSheet) {
        then();
    } else if (!sheetClosing) {
        sheetClosing = true;
        Application::popActivity(TransitionAnimation::FADE, std::move(then));
    }
}

LibrarySheet::LibrarySheet(std::function<Content()> source, std::function<void()> act, std::function<void(int)> step,
                           std::function<void()> shots)
    : Box(Axis::ROW), content(std::move(source)) {
    openSheet = this;
    sheetClosing = false;
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    // Drawn by hand, smaller, inside the panel.
    details = new RoomDetails();
    details->textBottom = kSheetTextBottom;
    details->setVisibility(Visibility::INVISIBLE);
    addView(details);
    addView(new RoomHints());

    registerAction("hints/ok"_i18n, BUTTON_A, [act](View*) {
        act();
        return true;
    });
    registerAction("hints/back"_i18n, BUTTON_B, [](View*) {
        close();
        return true;
    }, false, false, SOUND_BACK);
    const auto go = [this, step](const std::string& hint, ControllerButton button, int direction) {
        registerAction(hint, button, [this, step, direction](View*) {
            step(direction);
            read();
            return true;
        }, hint.empty(), true, SOUND_FOCUS_CHANGE);
    };
    go("catalog/previous"_i18n, BUTTON_LB, -1);
    go("catalog/next"_i18n, BUTTON_RB, 1);
    go("", BUTTON_NAV_LEFT, -1);
    go("", BUTTON_NAV_RIGHT, 1);
    registerAction("catalog/shots/see"_i18n, BUTTON_LSB, [shots](View*) {
        shots();
        return true;
    });
    setActionAvailable(BUTTON_LSB, false);
    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state != GestureState::END || status.position.y >= getY() + look::kFloor)
            return;
        // Where the panel is now: it may still be sliding in.
        const float panel = getX() + kPanelLeft + (1 - sheetIn(openedAt)) * kPanelWidth;
        if (status.position.x < panel) {
            close();
            return;
        }
        // On the panel: back to the details' own space, where a picture opens large.
        const float left = panel + kPanelPad - kDetailsLeft * kSheetScale;
        const float top = getY() + kSheetTop - kDetailsTop * kSheetScale;
        details->openPictureAt({(status.position.x - left) / kSheetScale, (status.position.y - top) / kSheetScale});
    }));
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            // Only while it is a pan: the other states come with an old delta.
            const bool moving = status.state == GestureState::START || status.state == GestureState::STAY ||
                                status.state == GestureState::END;
            if (moving && status.startPosition.x >= getX() + kPanelLeft)
                details->scrollBy(status.delta.y / kSheetScale);
        },
        PanAxis::VERTICAL));

    openedAt = getCPUTimeUsec();
    read();
}

LibrarySheet::~LibrarySheet() {
    if (openSheet == this)
        openSheet = nullptr;
}

void LibrarySheet::read() {
    readAt = getCPUTimeUsec();
    Content next = content();
    const bool fresh = next.key != shown.key, hint = next.action != shown.action || next.shots != shown.shots;
    shown = std::move(next);
    details->show(shown.info, fresh);
    if (!hint && !fresh)
        return;
    updateActionHint(BUTTON_A, shown.action.empty() ? "hints/ok"_i18n : shown.action);
    setActionAvailable(BUTTON_A, !shown.action.empty());
    setActionAvailable(BUTTON_LSB, shown.shots);
    Application::getGlobalHintsUpdateEvent()->fire();
}

void LibrarySheet::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                        FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    if (now - readAt > kSheetReadUsec)
        read();
    const float in = sheetIn(openedAt);
    const look::Colors colors = look::colorsOf(look::current());

    // The grid stays behind, darker; the floor and its hints are the room's.
    look::rect(vg, x, y, width, look::kFloor, a(nvgRGBAf(0, 0, 0, 0.55f * in)));
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y + look::kFloor, width, height - look::kFloor);
    nvgGlobalAlpha(vg, getAlpha());
    look::drawRoom(vg, look::current(), x, y);
    nvgRestore(vg);

    const float left = x + kPanelLeft + (1 - in) * kPanelWidth;
    look::rect(vg, left - 8, y, 8, look::kFloor, a(nvgRGBAf(0, 0, 0, 0.25f)));
    look::rect(vg, left, y, kPanelWidth * 2, look::kFloor, a(colors.wall));
    look::text(vg, look::elided(vg, shown.title, 34, look::titleFont(), kPanelWidth - 2 * kPanelPad),
               left + kPanelPad, y + 64, 34, look::titleFont(), a(colors.ink));
    if (!shown.state.empty())
        look::text(vg, look::elided(vg, shown.state, 20, look::boldFont(), kPanelWidth - 2 * kPanelPad),
                   left + kPanelPad, y + 98, 20, look::boldFont(), a(look::fade(colors.ink, 0.9f)));

    nvgSave(vg);
    nvgIntersectScissor(vg, left, y, kPanelWidth, look::kFloor);
    nvgTranslate(vg, left + kPanelPad - kDetailsLeft * kSheetScale, y + kSheetTop - kDetailsTop * kSheetScale);
    nvgScale(vg, kSheetScale, kSheetScale);
    details->draw(vg, 0, 0, look::kWidth, look::kHeight, style, ctx);
    nvgRestore(vg);

    Box::draw(vg, x, y, width, height, style, ctx);
}

// MARK: - LibraryView

std::vector<LibraryView*> LibraryView::views;

void LibraryView::urlChanged(bool catalog) {
    for (LibraryView* view : std::vector<LibraryView*>(views)) {
        // Not under a sheet or a keyboard: the catalog would go, and the grid
        // cell the focus goes back to with it.
        if (isInside(Application::getCurrentFocus(), view))
            view->applyUrl(catalog);
        else
            view->urlPending = std::max(view->urlPending, catalog ? 1 : 0);
    }
}

void LibraryView::applyUrl(bool catalog) {
    if (catalog)
        catalogChanged();
    else
        load(false);  // the catalog again, from its copy: the new statistics come with it
}

void LibraryView::hideFewChanged(int hideFew) {
    for (LibraryView* view : std::vector<LibraryView*>(views)) {
        // At once in memory: a savePrefs() of this room must not write the old one back.
        view->prefs.hideFew = hideFew;
        if (isInside(Application::getCurrentFocus(), view))
            view->applyFew();
        else
            view->fewPending = true;
    }
}

void LibraryView::applyFew() {
    arrange();
    fill();  // the selected game stays selected when it is still listed
}

void LibraryView::fileSourcesChanged() {
    const std::string path = library::folder() + "/cache/file_sources.json";
    for (LibraryView* view : std::vector<LibraryView*>(views)) {
        // At once in memory: a saveFileSources() of this room must not write the old list back.
        library::files::loadSources(path, view->fileSources);
        if (isInside(Application::getCurrentFocus(), view))
            view->applyFileSources();
        else
            view->fileSourcesPending = true;
    }
}

void LibraryView::applyFileSources() {
    readFileSources(true);  // the games with a file are listed again, from the sources as they are now
}

LibraryView::LibraryView() {
    views.push_back(this);
    prefs = store.prefs();
    // The file sources the user kept: their cached files show at once, and the indexes are read again.
    library::files::loadSources(library::folder() + "/cache/file_sources.json", fileSources);
    readFileSources(true);
    // What the trackers do, for the tests on the console. Hosts only.
    library::SourceFinder::instance().setLog([](const std::string& line) {
        emu::liblog::write(line);
        emu::liblog::flushSoon();
    });

    const auto whole = [this](View* view) {
        view->setPositionType(PositionType::ABSOLUTE);
        view->setPositionTop(0);
        view->setPositionLeft(0);
        view->setWidth(look::kWidth);
        view->setHeight(look::kHeight);
        addView(view);
    };
    menu = new RoomMenu();
    whole(menu);
    grid = new LibraryGrid();
    grid->setVisibility(Visibility::GONE);
    whole(grid);

    menu->onMove = [this] {
        if (entryAt(indexOf(menu->selected())))
            selectedId = menu->selected();
        applyActions();
    };
    // The pictures of the game the list stopped on, first.
    menu->onSettled = [this] {
        if (const library::Entry* entry = selectedEntry())
            focus(*entry);
    };
    grid->card = [this](size_t i) { return i < shown.count ? cardOf(onPage(i)) : GridCard{}; };
    grid->onMove = [this](size_t i) {
        if (i < shown.count)
            selectedId = library::entryKey(loaded.catalog.entries[onPage(i)]);
        applyActions();
        focusSoon();
    };
    grid->onPick = [this](size_t) { openDetails(); };

    // Over the page on the top line: its left half is ZL, its right half ZR.
    auto* pages = new Box();
    pages->setPositionType(PositionType::ABSOLUTE);
    pages->setPositionTop(kTopLine - 34);
    pages->setPositionLeft(0);
    pages->setWidth(kLeft + kListTopWidth);
    pages->setHeight(48);
    pages->addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        const float in = status.position.x - getX() - kLeft - pageLeft;
        if (status.state == GestureState::END && pageWidth > 0 && in > -16 && in < pageWidth + 16)
            turnPage(in < pageWidth / 2 ? -1 : 1, false);
    }));
    addView(pages);
    grid->updateActionHint(BUTTON_A, "catalog/details"_i18n);

    registerAction("catalog/options"_i18n, BUTTON_X, [this](View*) {
        openOptions();
        return true;
    });
    registerAction("catalog/view_grid"_i18n, BUTTON_Y, [this](View*) {
        toggleView();
        return true;
    });
    registerAction("library/list/hint_search"_i18n, BUTTON_BACK, [this](View*) {
        openSearch();
        return true;
    });
    registerAction("catalog/update"_i18n, BUTTON_START, [this](View*) {
        refreshAll();
        return true;
    });
    registerAction("catalog/shots/see"_i18n, BUTTON_LSB, [this](View*) {
        openShots();
        return true;
    });
    registerAction("", BUTTON_LT, [this](View*) {
        turnPage(-1, false);
        return true;
    }, true, true, SOUND_FOCUS_CHANGE);
    registerAction("", BUTTON_RT, [this](View*) {
        turnPage(1, false);
        return true;
    }, true, true, SOUND_FOCUS_CHANGE);
    // The list and the grid let these through at their first and last game:
    // the page before, the page after.
    registerAction("", BUTTON_NAV_UP, [this](View*) { return turnPage(-1, true); }, true, true,
                   SOUND_FOCUS_CHANGE);
    registerAction("", BUTTON_NAV_DOWN, [this](View*) { return turnPage(1, false); }, true, true,
                   SOUND_FOCUS_CHANGE);

    // What ends frees or takes room on the disks, and may be a new game.
    torrentToken = TorrentService::instance().subscribe([this](const TorrentEvent& event) {
        stale = true;
        if (event.removed || event.status.state == TorrentState::Done)
            consoleStale = true;
    });
    installToken = InstallService::instance().subscribe([this](const InstallEvent& event) {
        stale = true;
        if (event.removed || event.status.state == InstallState::Done || event.status.state == InstallState::Failed)
            consoleStale = true;
    });

    fill();
    // From the copy on the card when there is one: no request.
    load(false);
    readConsole();
}

LibraryView::~LibraryView() {
    views.erase(std::remove(views.begin(), views.end(), this), views.end());
    *alive = false;
    library::SourceFinder::instance().want("", {});
    if (stopLoad)
        stopLoad->store(true);
    for (auto& [url, image] : images)
        if (image.stop)
            image.stop->store(true);
    TorrentService::instance().unsubscribe(torrentToken);
    TorrentService::instance().stopPrefetch();
    InstallService::instance().unsubscribe(installToken);
}

View* LibraryView::getDefaultFocus() { return gridShown ? grid : menu->getDefaultFocus(); }

// The console and the disks are asked again; the catalog is not, unless the
// file on the card is another one than the one in memory.
void LibraryView::lookAgain() { readConsole(); }

// MARK: Reading

void LibraryView::load(bool refresh) {
    // One update at a time: each one holds a thread of the app's pool until the server answers.
    if (refresh && updating)
        return;
    loading = true;
    updating = refresh;
    linesStale = true;
    if (loaded.catalog.entries.empty())
        fill();
    const unsigned ticket = ++loadTicket;
    // The one before is not wanted any more: its download ends at the next piece.
    if (stopLoad)
        stopLoad->store(true);
    stopLoad = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<bool> token = alive;
    brls::async([this, token, ticket, refresh, stop = stopLoad] {
        const library::Store disk;
        // Straight to the file: the catalog is never whole in memory.
        const library::Fetch fetch = [stop](const std::string& url, const std::string& path) {
            std::string error;
            bool tooLarge = false;
            const Progress cap = [&tooLarge, &stop](uint64_t done, uint64_t total) {
                tooLarge = done > library::kMaxBytes || total > library::kMaxBytes;
                return !tooLarge && !stop->load();
            };
            const bool ok = httpGetToFile(url, path, kCatalogTimeout, cap, error);
            return tooLarge ? library::Problem::TooLarge : ok ? library::Problem::None : library::Problem::Network;
        };
        auto result = std::make_shared<library::Loaded>(disk.load(refresh, fetch));
        // The sources of each game, from the user's statistics, when there are: before the catalog is shown.
        if (!result->catalog.entries.empty()) {
            const library::Fetch fetchStats = [stop](const std::string& url, const std::string& path) {
                std::string error;
                bool tooLarge = false;
                const Progress cap = [&tooLarge, &stop](uint64_t done, uint64_t total) {
                    tooLarge = done > library::kMaxStatsBytes || total > library::kMaxStatsBytes;
                    return !tooLarge && !stop->load();
                };
                const bool ok = httpGetToFile(url, path, kCatalogTimeout, cap, error);
                return tooLarge ? library::Problem::TooLarge : ok ? library::Problem::None : library::Problem::Network;
            };
            try {
                const int64_t start = emu::liblog::nowUs();
                const library::LoadedStats stats = library::loadStats(disk, refresh, fetchStats);
                const size_t given = library::applyStats(stats.stats, result->catalog.entries);
                if (stats.source != library::Source::None)
                    emu::liblog::note("Stats: {} of {} games from {}{}, {} in the file, problem {}, {} ms", given,
                                      result->catalog.entries.size(),
                                      stats.source == library::Source::Url ? "the address" : "the card",
                                      stats.stale ? " (older copy)" : "", stats.stats.size(),
                                      static_cast<int>(stats.problem), (emu::liblog::nowUs() - start) / 1000);
            } catch (...) {
                // Out of memory for them: the catalog is shown without, as before.
            }
        }
        // No more than kMaxImageCache of pictures kept, the oldest going first.
        if (result->problem == library::Problem::None && !result->catalog.entries.empty())
            disk.trimImages();
        brls::sync([this, token, ticket, refresh, result] {
            if (!*token || ticket != loadTicket)
                return;
            loading = updating = false;
            size_t added = 0;
            for (const library::Entry& entry : result->catalog.entries)
                added += byId.count(library::entryKey(entry)) ? 0 : 1;
            const bool first = byId.empty();
            loaded = std::move(*result);
            const size_t games = loaded.catalog.entries.size();
            // What the update gave: an older copy on the screen and why, or
            // how many games and how many of them are new.
            if (loaded.problem != library::Problem::None && games > 0)
                Application::notify(problemText(loaded.problem) + " " + "catalog/copy_shown"_i18n);
            else if (refresh && loaded.problem != library::Problem::None)
                Application::notify(problemText(loaded.problem));
            else if (refresh && loaded.source != library::Source::None)
                Application::notify(first || games == 0 ? (games == 1 ? "library/list/count_one"_i18n
                                                                      : brls::getStr("library/list/count_many", games))
                                                        : brls::getStr("catalog/updated", games, added));
            listFileGames();
            // The pictures on the card were just trimmed: each is looked for again.
            forgetImages();
            remark(true);
            if (const library::Entry* entry = selectedEntry(); entry && !gridShown)
                focus(*entry);
        });
    });
}

void LibraryView::readConsole() {
    consoleStale = false;
    lastConsole = Clock::now();
    const unsigned ticket = ++consoleTicket;
    std::shared_ptr<bool> token = alive;
    brls::async([this, token, ticket] {
        std::set<uint64_t> ids;
        if (const auto list = switchgames::list())
            ids.insert(list->begin(), list->end());
        const library::InstalledVersions versions = switchgames::installedVersions();
        const std::string stamp = library::Store().cardStamp();
        library::Space free;
        bool known = readInstallSpace(free);
        if (!known) {
            std::error_code ec;
            const fs::space_info disk = fs::space(emu::fromUtf8(library::folder()).parent_path(), ec);
            known = !ec;
            free.card = known ? static_cast<uint64_t>(disk.available) : 0;
        }
        brls::sync([this, token, ticket, ids = std::move(ids), versions, free, known, stamp] {
            if (!*token || ticket != consoleTicket)
                return;
            installed = ids;
            installedVersions = versions;
            space = free;
            spaceKnown = known;
            stale = consoleRead = true;
            // Another file on the card than the one in memory, or one where
            // there was none: read. The same file is not read twice.
            if (!loading && loaded.source != library::Source::Url && stamp != loaded.stamp)
                load(false);
        });
    });
}

void LibraryView::remark(bool force) {
    const perflog::Scope timed(PERF_LIBRARY_REMARK);
    stale = false;
    lastRead = Clock::now();
    torrents = TorrentService::instance().snapshot();
    installs = InstallService::instance().snapshot();
    queued.clear();
    for (size_t i = 0; i < torrents.size(); i++)
        queued[torrents[i].id] = i;
    const library::Marker::Update done =
        marker.update(loaded.catalog, byId, installed, torrents, installs, space, force || consoleRead);
    consoleRead = false;
    bool changed = force || done.moved;
    // What A does is written on the rows: the console's games come a while
    // after the badge of an install that ended, and change it alone.
    if (done.all) {
        std::vector<library::Act> now(marker.marked().badges.size());
        for (size_t i = 0; i < now.size(); i++)
            now[i] = actAt(i);
        changed = changed || now != acts;
        acts = std::move(now);
    } else {
        for (size_t i : done.touched) {
            const library::Act act = actAt(i);
            changed = changed || i >= acts.size() || acts[i] != act;
            if (i < acts.size())
                acts[i] = act;
        }
    }
    linesStale = true;
    // A step of a download: the cards of the queue on the page; fill() below does them all.
    if (!changed && gridShown)
        for (size_t at = 0; at < shown.count; at++)
            if (queued.count(loaded.catalog.entries[onPage(at)].id))
                grid->refresh(at);
    if (changed) {
        if (done.all || library::readsMarks(queryOf()))
            arrange(true);
        fill();
    } else if (!gridShown) {
        // A step of a download: its percent on its row, when the row is on the page.
        for (const TorrentStatus& torrent : torrents)
            if (const size_t index = indexOf(torrent.id); index != std::string::npos)
                menu->setValue(torrent.id, rowValue(index));
        menu->refresh();
    }
}

void LibraryView::arrange(bool spare) {
    const perflog::Scope timed(PERF_LIBRARY_ARRANGE);
    std::vector<library::Mark> marks(loaded.catalog.entries.size());
    // Only what is kept: the order does not wait for any tracker, nor move when one answers.
    const bool byTrackers = prefs.sort == library::Sort::SourcesMost || prefs.hideFew > 0;
    sourcesArranged = library::SourceFinder::instance().version();
    const library::SourcesById sources = byTrackers ? library::SourceFinder::instance().all() : library::SourcesById{};
    for (size_t i = 0; i < marks.size() && i < marker.marked().badges.size(); i++) {
        const library::Badge badge = marker.marked().badges[i];
        marks[i] = {badge == library::Badge::Installed, marker.marked().fits[i].fit};
        marks[i].queued = badge != library::Badge::None && badge != library::Badge::Installed;
        marks[i].update = library::updateAvailable(loaded.catalog.entries[i], installed.count(loaded.catalog.entries[i].titleId) > 0,
                                                   installedVersions);
        if (loaded.catalog.entries[i].seeders >= 0)
            marks[i].seeders = loaded.catalog.entries[i].seeders;
        else if (const auto found = sources.find(loaded.catalog.entries[i].id); found != sources.end()) {
            marks[i].seeders = found->second.seeders;
            marks[i].peers = found->second.peers;
        }
    }
    for (size_t i = 0; i < marks.size(); i++)
        marks[i].sourced = fileMatches.has(loaded.catalog.entries[i].titleId);
    // The page on the screen and the game selected do not change under the user:
    // nor do the pages before it, whose games would pull this page's up.
    if (spare && !arranged.order.empty()) {
        for (size_t at = 0; at < shown.first + shown.count && at < arranged.order.size(); at++)
            if (const size_t index = arranged.order[at]; index < marks.size())
                marks[index].spared = true;
        if (const size_t index = indexOf(selectedId); index < marks.size())
            marks[index].spared = true;
    }
    arranged = library::arrange(loaded.catalog, marks, queryOf());
}

library::Query LibraryView::queryOf() const {
    // The order of the fields: search, sort, fitsOnly, hideFew, onlySourced, updatesOnly.
    return {search, prefs.sort, prefs.fitsOnly, prefs.hideFew, onlySourced(), prefs.updatesOnly};
}

// MARK: Looking things up

size_t LibraryView::indexOf(const std::string& id) const {
    const auto found = byId.find(id);
    return found == byId.end() ? std::string::npos : found->second;
}

const library::Entry* LibraryView::entryAt(size_t index) const {
    return index < loaded.catalog.entries.size() && index < marker.marked().badges.size()
               ? &loaded.catalog.entries[index]
               : nullptr;
}

const library::Entry* LibraryView::selectedEntry() const { return entryAt(indexOf(selectedId)); }

// From the file, once for the game on the screen. Empty when the file is no
// longer the one the catalog was read from: the next read of the room fixes it.
const library::Details& LibraryView::detailsOf(const library::Entry& entry) const {
    // The key, not the id: entries without a magnet all have an empty id.
    const std::string key = library::entryKey(entry);
    if (detailsId != key) {
        details = {};
        library::readDetails(loaded.file, entry, details);
        detailsId = key;
    }
    return details;
}

const TorrentStatus* LibraryView::torrentOf(const library::Entry& entry) const {
    // Only details: no torrent is called by an empty id.
    if (entry.id.empty()) return nullptr;
    const auto found = queued.find(entry.id);
    return found == queued.end() ? nullptr : &torrents[found->second];
}

// MARK: Words

// The page buttons sit by the page, not on the floor: it has no room for two more hints.
std::string LibraryView::pageText() const {
    std::string text = brls::getStr("catalog/page", shown.page + 1, shown.pages);
    if (shown.page > 0)
        text = "ZL ‹ " + text;
    if (shown.page + 1 < shown.pages)
        text += " › ZR";
    return text;
}

// The count with the thousands separator of the language: 19.390 in pt-BR, 19,390 in en-US.
static std::string groupedCount(size_t n) {
    const std::string locale = brls::Application::getLocale();
    const auto is = [&locale](const char* language) { return locale.rfind(language, 0) == 0; };
    const char separator = is("pt") || is("de") || is("es") || is("it") ? '.' : is("fr") || is("ru") ? ' ' : ',';
    const std::string digits = std::to_string(n);
    std::string out;
    for (size_t i = 0; i < digits.size(); i++) {
        if (i > 0 && (digits.size() - i) % 3 == 0)
            out += separator;
        out += digits[i];
    }
    return out;
}

// "Page 2 of 9  ·  42 games", then what narrows the list. The page is named only when there are
// more than one. The updating status is not here: it has its own place, see draw().
std::string LibraryView::topLine() const {
    const size_t all = loaded.catalog.entries.size(), count = arranged.order.size();
    std::string line;
    if (all == 0)
        return line;
    if (shown.pages > 1)
        add(line, pageText());
    if (search.empty() && !prefs.fitsOnly && !prefs.updatesOnly && arranged.fewHidden == 0)
        add(line, all == 1 ? "library/list/count_one"_i18n : brls::getStr("library/list/count_many", groupedCount(all)));
    else
        add(line, brls::getStr("library/list/count_filtered", groupedCount(count), groupedCount(all)));
    if (!search.empty())
        add(line, brls::getStr("catalog/top/search", search));
    if (prefs.fitsOnly)
        add(line, "catalog/top/fits"_i18n);
    if (prefs.updatesOnly)
        add(line, "catalog/top/updates"_i18n);
    if (arranged.noSize > 0)
        add(line, brls::getStr("catalog/top/no_size", arranged.noSize));
    if (arranged.fewHidden > 0)
        add(line, brls::getStr("catalog/top/few_hidden", arranged.fewHidden));
    return line;
}

std::string LibraryView::footLine() const {
    std::string line;
    if (spaceKnown) {
        add(line, brls::getStr("catalog/free/card", torrentSizeText(space.card)));
        if (space.hasInternal)
            add(line, brls::getStr("catalog/free/internal", torrentSizeText(space.internal)));
    }
    if (loaded.source == library::Source::None)
        return line;
    add(line, loaded.source == library::Source::Url ? "catalog/from/url"_i18n : "catalog/from/card"_i18n);
    if (loaded.readAt > 0)
        add(line, brls::getStr("catalog/read_at", ageText(loaded.readAt)));
    if (loaded.catalog.ignored > 0)
        add(line, loaded.catalog.ignored == 1 ? "catalog/ignored_one"_i18n
                                              : brls::getStr("catalog/ignored", loaded.catalog.ignored));
    return line;
}

bool LibraryView::updateAt(size_t index) const {
    const library::Entry* entry = entryAt(index);
    if (!entry || index >= marker.marked().badges.size())
        return false;
    // Only where nothing is downloading the game: a download's own badge stays.
    const library::Badge badge = marker.marked().badges[index];
    if (badge != library::Badge::None && badge != library::Badge::Installed && badge != library::Badge::Finished)
        return false;
    return library::updateAvailable(*entry, installed.count(entry->titleId) > 0, installedVersions);
}

std::string LibraryView::badgeText(size_t index, bool brief) const {
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return "";
    if (updateAt(index))
        return "catalog/badge/update"_i18n;
    switch (marker.marked().badges[index]) {
    case library::Badge::None:
        return "";
    // Over a card of the grid there is room for a few letters.
    case library::Badge::Fetching:
        return brief ? "catalog/badge/fetching"_i18n : "torrents/state/fetching"_i18n;
    case library::Badge::Choosing:
        return brief ? "catalog/badge/choosing"_i18n : "torrents/state/choosing"_i18n;
    case library::Badge::Queued:
        return "torrents/state/queued"_i18n;
    case library::Badge::Downloading: {
        const TorrentStatus* torrent = torrentOf(*entry);
        if (!torrent || torrent->bytesTotal == 0)
            return "torrents/state/running"_i18n;
        // Installing as it downloads: both as one, as in Downloads.
        if (torrent->stream) {
            const auto install = std::find_if(installs.begin(), installs.end(),
                                              [torrent](const InstallStatus& i) { return i.id == torrent->id; });
            std::string text = brls::getStr("catalog/badge/streaming",
                                            library::streamPercent(*torrent, install == installs.end() ? nullptr : &*install));
            if (!brief && torrent->state == TorrentState::Running)
                text += kBetween + brls::getStr("torrents/speed", torrentSizeText(torrent->downBps));
            return text;
        }
        const int percent = std::clamp(static_cast<int>(torrent->bytesDone * 100 / torrent->bytesTotal), 0, 99);
        std::string text = brls::getStr("catalog/badge/downloading", percent);
        if (!brief && torrent->state == TorrentState::Running)
            text += kBetween + brls::getStr("torrents/speed", torrentSizeText(torrent->downBps));
        return text;
    }
    case library::Badge::Paused:
        return "torrents/state/paused"_i18n;
    case library::Badge::Failed:
        return "torrents/state/failed"_i18n;
    case library::Badge::Finished:
        return "torrents/state/done"_i18n;
    case library::Badge::Installing:
        return "torrents/install/state/running"_i18n;
    case library::Badge::Installed:
        return "torrents/install/state/done"_i18n;
    }
    return "";
}

std::string LibraryView::fitText(size_t index) const {
    const library::Entry* entry = entryAt(index);
    if (!entry || !spaceKnown)
        return "";
    const library::Fitting fit = marker.marked().fits[index];
    const bool downloaded = marker.marked().badges[index] == library::Badge::Finished;
    switch (fit.fit) {
    case library::Fit::NotNeeded:
        return "";
    case library::Fit::Unknown:
        return "catalog/fit/unknown"_i18n;
    case library::Fit::Both:
        return "catalog/fit/both"_i18n;
    case library::Fit::CardOnly:
        return "catalog/fit/card"_i18n;
    case library::Fit::InternalOnly:
        return "catalog/fit/internal"_i18n;
    case library::Fit::DownloadOnly:
        return downloaded ? "catalog/fit/no_install"_i18n : "catalog/fit/download_only"_i18n;
    case library::Fit::No:
        return brls::getStr("catalog/fit/no", torrentSizeText(fit.missing));
    }
    return "";
}

library::Act LibraryView::actAt(size_t index) const {
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return library::Act::Download;
    const library::Act act = library::actOf(*entry, marker.marked().badges[index], installed, torrentOf(*entry));
    // A game a file source lists is got from there, with no torrent behind it.
    if (act == library::Act::None && fileMatches.has(entry->titleId))
        return library::Act::Download;
    return act;
}

std::string LibraryView::actionHint(size_t index) const {
    if (!entryAt(index))
        return "";
    switch (actAt(index)) {
    case library::Act::Play:
        return "emu/play"_i18n;
    case library::Act::Choose:
        return "torrents/choose"_i18n;
    case library::Act::Follow:
        return "catalog/see_downloads"_i18n;
    case library::Act::None:
        return "catalog/only_details"_i18n;
    case library::Act::Download:
        break;
    }
    return "catalog/download"_i18n;
}

RoomInfo LibraryView::infoOf(size_t index, bool sheet) const {
    RoomInfo info;
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return info;
    info.cover = imageFile(entry->cover);
    if (info.cover.empty())
        info.placeholder = entry->title;
    const library::Details& more = detailsOf(*entry);
    info.coming = coming(entry->cover);
    for (const std::string& shot : more.screenshots) {
        if (const std::string file = imageFile(shot); !file.empty())
            info.shots.push_back(file);
        info.coming = info.coming || coming(shot);
    }

    if (entry->year > 0)
        add(info.facts, std::to_string(entry->year));
    add(info.facts, join(more.genre, ", "));
    add(info.facts, more.developer);
    if (more.publisher != more.developer)
        add(info.facts, more.publisher);

    const auto line = [&info](const std::string& name, const std::string& value) {
        if (!value.empty())
            info.text += (info.text.empty() ? "" : "\n") + name + ": " + value;
    };
    // What the console has of the update: its version, or none; empty when the game is not installed.
    std::string installedVersion;
    if (entry->latestVersion > 0 && installed.count(entry->titleId)) {
        const auto found = installedVersions.find(entry->titleId | library::kUpdateBit);
        installedVersion = found == installedVersions.end() ? "catalog/about/no_update"_i18n
                                                            : std::to_string(found->second);
    }
    const auto about = [&] {
        if (entry->latestVersion > 0) {
            line("catalog/about/latest_version"_i18n, std::to_string(entry->latestVersion));
            line("catalog/about/installed_version"_i18n, installedVersion);
        }
        line("catalog/about/size"_i18n, entry->size);
        line("catalog/about/interface"_i18n, join(more.interfaceLang, ", "));
        line("catalog/about/voice"_i18n, join(more.voiceLang, ", "));
        line("catalog/about/performance"_i18n, more.performance);
        line("catalog/about/sources"_i18n, sourcesText(*entry, false));
    };
    // Each DLC, and whether the console has it: the first ones, the rest counted.
    const auto dlcs = [&] {
        constexpr size_t kShownDlcs = 40;
        if (more.dlcs.empty())
            return;
        std::string list = "catalog/about/dlcs"_i18n;
        for (size_t i = 0; i < more.dlcs.size() && i < kShownDlcs; i++) {
            const library::Dlc& dlc = more.dlcs[i];
            list += "\n- " + (dlc.name.empty() ? "catalog/about/dlc"_i18n : dlc.name);
            if (installedVersions.count(dlc.titleId))
                list += " (" + "catalog/about/dlc_installed"_i18n + ")";
        }
        if (more.dlcs.size() > kShownDlcs)
            list += "\n" + brls::getStr("catalog/about/more_dlcs", static_cast<int>(more.dlcs.size() - kShownDlcs));
        info.text += (info.text.empty() ? "" : "\n") + list;
    };
    info.text = fitText(index);
    // In the sheet the facts come first; in the list, the description.
    if (sheet) {
        about();
        dlcs();
    }
    if (!more.description.empty())
        info.text += (info.text.empty() ? "" : "\n\n") + more.description + (sheet ? "" : "\n");
    if (!sheet) {
        about();
        dlcs();
    }
    if (!sheet)
        info.note = joined(badgeText(index, false), loadingText(*entry));
    return info;
}

GridCard LibraryView::cardOf(size_t index) const {
    GridCard card;
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return card;
    card.key = library::entryKey(*entry);
    card.title = entry->title;
    card.cover = imageFile(entry->cover);
    card.badge = badgeText(index, true);
    card.sources = sourcesText(*entry, true);
    // Only what does not fit is marked: the ones that do stay clean.
    const library::Fit fit = marker.marked().fits[index].fit;
    const bool downloaded = marker.marked().badges[index] == library::Badge::Finished;
    const bool updating = updateAt(index);
    if (!updating && spaceKnown && marker.marked().badges[index] == library::Badge::None && fit == library::Fit::No) {
        card.dim = true;
        card.badge = "catalog/card/no_fit"_i18n;
    } else if (!updating && spaceKnown && fit == library::Fit::DownloadOnly &&
               (downloaded || marker.marked().badges[index] == library::Badge::None)) {
        card.dim = !downloaded;
        card.badge = "catalog/card/no_install"_i18n;
    }
    return card;
}

LibrarySheet::Content LibraryView::sheetOf(size_t index) const {
    LibrarySheet::Content content;
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return content;
    content.key = library::entryKey(*entry);
    content.title = entry->title;
    content.state = joined(badgeText(index, false), loadingText(*entry));
    content.info = infoOf(index, true);
    // Only details: A has nothing to do, so it is not offered.
    content.action = actAt(index) == library::Act::None ? "" : actionHint(index);
    content.shots = !detailsOf(*entry).screenshots.empty();
    return content;
}

// "3 sources" on a card, nothing there without a value; "Sources: 3 · 5
// downloading" in the details, "—" without.
std::string LibraryView::sourcesText(const library::Entry& entry, bool brief) const {
    // Only details: no magnet, so no tracker is asked, and there is nothing to wait for.
    if (entry.id.empty() && entry.seeders < 0) return brief ? "" : "—";
    // What the catalog says first: at once, and no tracker is asked for it.
    library::Sources sources = library::SourceFinder::instance().get(entry.id);
    if (entry.seeders >= 0)
        sources = {entry.seeders, entry.leechers, -1, 0};
    // No counts, only the peers an announce gave: at least that many, seeds or not.
    // "0 peers" says the torrent looks dead.
    const std::string peers = sources.seeders >= 0 || sources.peers < 0 ? ""
                              : sources.peers == 0                     ? "catalog/sources/no_peers"_i18n
                                                                       : brls::getStr("catalog/sources/peers", sources.peers);
    if (brief) {
        // On a cover and a row: the number when it is known, "…" while the
        // details are fetched, "?" when they were asked and nothing came.
        const library::FetchState state = fetchOf(entry);
        const std::string busy = state == library::FetchState::Busy ? "…" : "";
        if (!peers.empty())
            return busy.empty() ? peers : peers + " " + busy;
        if (sources.seeders < 0)
            return state == library::FetchState::Failed ? "?" : busy;
        const std::string count = sources.seeders == 1 ? "catalog/sources/one"_i18n
                                                       : brls::getStr("catalog/sources/many", sources.seeders);
        return busy.empty() ? count : count + " " + busy;
    }
    if (!peers.empty())
        return peers;
    if (sources.seeders < 0)
        return library::SourceFinder::instance().asking(entry.id) ? "catalog/sources/loading"_i18n : "—";
    return sources.leechers < 0 ? std::to_string(sources.seeders)
                                : std::to_string(sources.seeders) + kBetween +
                                      brls::getStr("catalog/sources/leechers", sources.leechers);
}

library::FetchState LibraryView::fetchOf(const library::Entry& entry) const {
    // Only details: nothing is fetched and nothing is asked, only what it says.
    if (entry.id.empty()) return entry.seeders >= 0 ? library::FetchState::Ready : library::FetchState::Unknown;
    // Its file list, fetched ahead (TorrentService::prefetch), with its sources.
    library::FetchState list = library::FetchState::Unknown;
    const auto found = fileLists.find(entry.id);
    switch (found == fileLists.end() ? TorrentService::PrefetchState::Unknown : found->second) {
    case TorrentService::PrefetchState::Unknown: list = library::FetchState::Unknown; break;
    case TorrentService::PrefetchState::Busy: list = library::FetchState::Busy; break;
    case TorrentService::PrefetchState::Ready: list = library::FetchState::Ready; break;
    case TorrentService::PrefetchState::Failed: list = library::FetchState::Failed; break;
    }
    const library::SourceFinder& finder = library::SourceFinder::instance();
    if (entry.seeders >= 0)
        return library::combined(library::FetchState::Ready, list);
    const library::Sources kept = finder.get(entry.id);
    if (kept.seeders >= 0 || kept.peers >= 0)
        return library::combined(library::FetchState::Ready, list);
    if (finder.asking(entry.id))
        return library::combined(library::FetchState::Busy, list);
    // Its trackers answered and none knew it, or none of them answered this round.
    if (kept.at > 0 || (finder.idle() && std::find(sourcesOf.begin(), sourcesOf.end(), entry.id) != sourcesOf.end()))
        return library::combined(library::FetchState::Failed, list);
    return library::combined(library::FetchState::Unknown, list);
}

std::string LibraryView::rowValue(size_t index) const {
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return "";
    const std::string badge = badgeText(index, true), sources = sourcesText(*entry, true);
    return badge.empty() ? sources : sources.empty() ? badge : badge + kBetween + sources;
}

void LibraryView::refreshFetch() {
    if (gridShown) {
        grid->refresh();
        return;
    }
    for (size_t at = 0; !arranged.order.empty() && at < shown.count; at++)
        if (const library::Entry* entry = entryAt(onPage(at)))
            menu->setValue(library::entryKey(*entry), rowValue(onPage(at)));
    menu->refresh();
}

// "Loading details…" while its cover, a screenshot or its sources are still
// asked for: without it the details look final while parts are on the way.
std::string LibraryView::loadingText(const library::Entry& entry) const {
    bool waiting = coming(entry.cover) ||
                   (!entry.id.empty() && library::SourceFinder::instance().asking(entry.id));
    for (const std::string& shot : detailsOf(entry).screenshots)
        waiting = waiting || coming(shot);
    return waiting ? "catalog/details_loading"_i18n : "";
}

void LibraryView::wantSources() {
    std::vector<std::string> ids;
    std::vector<library::Entry> page;
    for (size_t i = 0; !arranged.order.empty() && i < shown.count; i++)
        if (const library::Entry* entry = entryAt(onPage(i))) {
            ids.push_back(entry->id);
            page.push_back(*entry);
        }
    if (ids == sourcesOf)
        return;
    sourcesOf = std::move(ids);
    library::SourceFinder::instance().want(loaded.file, std::move(page));
}

// MARK: Pictures

std::string LibraryView::imageFile(const std::string& url) const {
    if (url.empty())
        return "";
    const auto found = images.find(url);
    return found != images.end() && found->second.state == Image::Here ? found->second.path : "";
}

bool LibraryView::coming(const std::string& url) const {
    const auto found = url.empty() ? images.end() : images.find(url);
    return found != images.end() && found->second.state == Image::Asked;
}

// Once per picture: from the card when it is there, else from its address,
// up to kMaxImageBytes. Asked for again while it waits: it moves up, never down.
// The card is looked at on its own thread (`cards`), the network has its own
// workers (`fetcher`): a picture kept on the card never waits for a download.
void LibraryView::want(const std::string& url, long timeout, library::ImagePriority priority) {
    if (url.empty())
        return;
    if (const auto found = images.find(url); found != images.end()) {
        if (found->second.state == Image::Asked)
            reprioritize(url, priority, false);
        return;
    }
    Asked asked;
    asked.stop = std::make_shared<std::atomic<bool>>(false);
    asked.priority = std::make_shared<std::atomic<int>>(static_cast<int>(priority));
    asked.path = store.imagePath(url);
    images[url] = asked;
    std::shared_ptr<bool> token = alive;
    const int64_t queuedUs = emu::liblog::nowUs();
    const std::string path = asked.path;
    const auto stop = asked.stop;
    // Its file's name, not its address: short, and no catalog URL in the log.
    // `slot`: of the network, "now" (kept for the game focused) or "any".
    const auto note = [path, queuedUs](library::ImagePriority at, const char* how, uint64_t got, int64_t startUs,
                                       const char* slot) {
        try {
            const std::string name = path.substr(path.find_last_of("/\\") + 1, 8);
            emu::liblog::note("Library: picture {} {} {}{}{}, {} KB, waited {} ms, took {} ms", library::nameOf(at),
                              name, how, *slot ? ", slot " : "", slot, got / 1024, (startUs - queuedUs) / 1000,
                              (emu::liblog::nowUs() - startUs) / 1000);
            emu::liblog::flushSoon();
        } catch (...) {
        }
    };
    // Here or failed, on the UI thread: a failure too, so "Loading…" gives way to the plain card.
    const auto done = [this, token, url, stop](bool here) {
        brls::sync([this, token, url, stop, here] {
            if (!*token)
                return;
            const auto found = images.find(url);
            if (found == images.end() || found->second.stop != stop)
                return;
            found->second.state = here ? Image::Here : Image::Failed;
            coverArrived(url);
        });
    };
    const auto download = [this, url, timeout, path, stop, note, done](library::ImagePriority at) {
        if (stop->load())
            return;
        // Whatever goes wrong here, the picture is said to have failed: never
        // left "asked" for ever.
        bool here = false;
        const int64_t startUs = emu::liblog::nowUs();
        const char* how = "failed";
        uint64_t got = 0;
        try {
            std::error_code ec;
            // One per job: a job that was stopped never touches the file of the next.
            const std::string part = path + "." + std::to_string(partNumber++) + ".part";
            fs::create_directories(emu::fromUtf8(path).parent_path(), ec);
            std::string error;
            const Progress cap = [stop](uint64_t done, uint64_t total) {
                return !stop->load() && done <= library::kMaxImageBytes && total <= library::kMaxImageBytes;
            };
            if (httpGetToFile(url, part, timeout, cap, error)) {
                const uint64_t size = fs::file_size(emu::fromUtf8(part), ec);
                fs::rename(emu::fromUtf8(part), emu::fromUtf8(path), ec);
                here = !ec;
                if (here) {
                    how = "fetched";
                    got = size;
                }
                // Turning pages downloads too: the ceiling of the pictures kept holds between updates.
                if (here && fetchedSinceTrim.fetch_add(size) + size >= kTrimEvery) {
                    fetchedSinceTrim = 0;
                    library::Store().trimImages();
                }
            }
            if (!here)
                fs::remove(emu::fromUtf8(part), ec);
        } catch (...) {
            here = false;
            how = "failed";
        }
        // No longer wanted while it came: not a failure of the network.
        if (!here && stop->load())
            how = "stopped";
        note(at, how, got, startUs, fetcher.onReserved() ? "now" : "any");
        done(here);
    };
    cards.push(url, priority, [this, token, url, path, stop, wanted = asked.priority, note, done, download](
                                  library::ImagePriority at) {
        if (stop->load())
            return;
        const int64_t startUs = emu::liblog::nowUs();
        bool here = false;
        uint64_t got = 0;
        try {
            std::error_code ec;
            here = fs::is_regular_file(emu::fromUtf8(path), ec);
            // Used again: the newest for trimImages, which takes the oldest first.
            if (here) {
                const uint64_t size = fs::file_size(emu::fromUtf8(path), ec);
                got = ec ? 0 : size;
                fs::last_write_time(emu::fromUtf8(path), fs::file_time_type::clock::now(), ec);
            }
        } catch (...) {
            here = false;
        }
        if (here) {
            note(at, "card", got, startUs, "");
            done(true);
            return;
        }
        // The game left while this looked (focus()): not downloaded. The UI
        // thread decides, as it may have been asked for again since.
        if (wanted->load() < 0) {
            brls::sync([this, token, url, stop, wanted, download] {
                if (!*token)
                    return;
                const auto found = images.find(url);
                if (found == images.end() || found->second.stop != stop)
                    return;
                if (wanted->load() < 0) {
                    images.erase(found);
                    return;
                }
                try {
                    if (!fetcher.push(url, static_cast<library::ImagePriority>(wanted->load()), download))
                        found->second.state = Image::Failed;
                } catch (...) {
                    found->second.state = Image::Failed;
                }
            });
            return;
        }
        // To the network, at the priority asked last. Asked again while this
        // looked: reprioritize() may have missed it in both queues, so it is
        // read once more after the push. Never below Ahead: -1 only means
        // "not wanted", and a download that started goes on.
        const auto now = [wanted] { return static_cast<library::ImagePriority>(std::max(0, wanted->load())); };
        if (!fetcher.push(url, now(), download)) {
            note(at, "failed", 0, startUs, "");
            done(false);
            return;
        }
        fetcher.prioritize(url, now());
    });
}

void LibraryView::reprioritize(const std::string& url, library::ImagePriority priority, bool exact) {
    const auto found = images.find(url);
    if (found == images.end() || !found->second.priority)
        return;
    std::atomic<int>& wanted = *found->second.priority;
    if (exact)
        wanted = static_cast<int>(priority);
    else if (wanted.load() < static_cast<int>(priority))
        wanted = static_cast<int>(priority);
    const auto now = static_cast<library::ImagePriority>(wanted.load());
    if (!fetcher.prioritize(url, now))
        cards.prioritize(url, now);
}

bool LibraryView::dropImage(const std::string& url) {
    const bool fromCards = cards.drop(url);
    const bool fromNetwork = fetcher.drop(url);
    return fromCards || fromNetwork;
}

void LibraryView::focus(const library::Entry& entry) {
    std::vector<std::string> urls;
    if (!entry.cover.empty())
        urls.push_back(entry.cover);
    for (const std::string& shot : detailsOf(entry).screenshots)
        urls.push_back(shot);
    // The game left: a cover of the page goes back to its place; a screenshot
    // still waiting is no longer wanted. One already downloading finishes, to the card.
    for (const std::string& url : focused) {
        if (contains(urls, url))
            continue;
        if (contains(wanted, url) || contains(ahead, url)) {
            reprioritize(url, contains(wanted, url) ? library::ImagePriority::Page : library::ImagePriority::Ahead, true);
            continue;
        }
        const auto found = images.find(url);
        if (found == images.end() || found->second.state != Image::Asked)
            continue;
        if (dropImage(url)) {
            found->second.stop->store(true);
            images.erase(found);
        } else if (found->second.priority) {
            // Looked for on the card right now: it stays there. Downloading: it finishes.
            found->second.priority->store(-1);
        }
    }
    focused = urls;
    focusedId = library::entryKey(entry);
    want(entry.cover, kCoverTimeout, library::ImagePriority::Now);
    for (const std::string& shot : detailsOf(entry).screenshots)
        want(shot, kImageTimeout, library::ImagePriority::Now);
    // In the list this is where the details of the game are first read: now it is known whether it has screenshots.
    if (!gridShown)
        applyActions();
    wantTorrents();
}

void LibraryView::focusSoon() {
    const unsigned ticket = ++focusTicket;
    std::shared_ptr<bool> token = alive;
    brls::delay(kFocusSettleMs, [this, token, ticket] {
        if (!*token || ticket != focusTicket)
            return;
        if (const library::Entry* entry = selectedEntry(); entry && library::entryKey(*entry) != focusedId)
            focus(*entry);
    });
}

// The covers of the page on the screen, of the grid or of the list, and of no
// other. The ones of the page before that were still waiting are not
// downloaded: turning pages past 50,000 games asks for few.
void LibraryView::wantCovers() {
    std::vector<std::string> next;
    for (size_t i = 0; !arranged.order.empty() && i < shown.count; i++)
        if (const library::Entry* entry = entryAt(onPage(i)); entry && !entry->cover.empty())
            next.push_back(entry->cover);
    for (const std::vector<std::string>* before : {&wanted, &ahead})
        for (const std::string& url : *before) {
            const auto found = images.find(url);
            if (found == images.end() || found->second.state != Image::Asked || contains(next, url) ||
                contains(focused, url))
                continue;
            found->second.stop->store(true);
            dropImage(url);
            images.erase(found);
        }
    ahead.clear();
    // Another page: its covers are waited for, the ones on the card too, until the grid decoded them.
    // Only then: a page the user stopped waiting for is not waited for again when a badge changes.
    const bool another = next != wanted;
    // A cover that failed is asked for again when its page is entered again.
    for (const std::string& url : next)
        if (const auto found = images.find(url);
            another && found != images.end() && found->second.state == Image::Failed)
            images.erase(found);
    for (const std::string& url : next)
        want(url, kCoverTimeout, library::ImagePriority::Page);
    wanted = std::move(next);
    if (!waiting && another) {
        waiting = true;
        waitSince = Clock::now();
        wantTorrents();  // the page left: its games that wait no longer
    }
}

// How many covers of the page are on the card or gave up; finished when the
// grid has decoded them too.
LibraryView::Covers LibraryView::coversProgress() const {
    Covers progress;
    progress.total = wanted.size();
    for (const std::string& url : wanted) {
        const auto found = images.find(url);
        progress.done += found == images.end() || found->second.state != Image::Asked ? 1 : 0;
    }
    progress.finished = progress.done == progress.total && (!gridShown || grid->ready());
    return progress;
}

// Called every frame while the covers of a page come. Nothing waits for them:
// a card is plain until its cover is decoded.
void LibraryView::waitForCovers() {
    const Covers progress = coversProgress();
    if (progress.finished) {
        waiting = false;
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - waitSince).count();
        size_t failed = 0;
        for (const std::string& url : wanted)
            failed += imageFile(url).empty() ? 1 : 0;
        brls::Logger::info("Library: the {} covers of the page in {} ms, {} missing", wanted.size(),
                           static_cast<long long>(took), failed);
        if (perf_on)
            perf_add(PERF_LIBRARY_COVERS, static_cast<uint64_t>(took) * 1000, wanted.size());
        wantAhead();
        wantTorrents();
    }
}

// To the card, not decoded: the next page opens from the card. Memory: the
// downloads' own buffers only; the card: up to a page of kMaxImageBytes,
// under the ceiling of the pictures kept.
void LibraryView::wantAhead() {
    const size_t from = shown.first + shown.count, to = std::min(arranged.order.size(), from + perPage());
    for (size_t i = from; i < to; i++)
        if (const library::Entry* entry = entryAt(arranged.order[i]); entry && !entry->cover.empty()) {
            want(entry->cover, kCoverTimeout, library::ImagePriority::Ahead);
            ahead.push_back(entry->cover);
        }
}

// "Loading covers 12 of 48" in the corner over the floor, while the covers of a
// page come, from kWaitQuietly on and for kNoteFor at most.
void LibraryView::drawCoversNote(NVGcontext* vg, float x, float y) {
    const Clock::duration since = Clock::now() - waitSince;
    if (!waiting || since < kWaitQuietly || since > kNoteFor || !isInside(Application::getCurrentFocus(), this))
        return;
    const Covers now = coversProgress();
    const look::Colors colors = look::colorsOf(look::current());
    const std::string text = brls::getStr("catalog/covers_loading", now.done, now.total);
    const float size = 18, padX = 18, h = 40;
    const float w = look::measure(vg, text, size, look::textFont()) + 2 * padX;
    const float left = x + look::kWidth - kLeft - w, top = y + look::kFloor - h - 16;
    look::rect(vg, left + 4, top + 4, w, h, a(nvgRGBAf(0, 0, 0, 0.2f)));
    look::rect(vg, left, top, w, h, a(colors.ink));
    look::text(vg, text, left + padX, top + 26, size, look::textFont(), a(colors.wall));
}

// The two ways to bring a catalog, under the two actions of the empty library: the paragraph
// of the catalog's text, wrapped to 560 px, a blank line between its paragraphs.
void LibraryView::drawEmptyNote(NVGcontext* vg, float x, float y) {
    if (!emptyNote)
        return;
    const look::Colors colors = look::colorsOf(look::current());
    const std::string text = brls::getStr("catalog/empty_body", store.userFile());
    float baseline = y + kNoteTop;
    size_t from = 0;
    while (from <= text.size()) {
        size_t end = text.find('\n', from);
        if (end == std::string::npos)
            end = text.size();
        const std::string paragraph = text.substr(from, end - from);
        if (paragraph.empty()) {
            baseline += kNoteLine;
        } else {
            for (const std::string& line : look::wrapped(vg, paragraph, 18, look::textFont(), kNoteWidth, 12)) {
                look::text(vg, line, x + kLeft, baseline, 18, look::textFont(), a(look::fade(colors.ink, 0.85f)));
                baseline += kNoteLine;
            }
        }
        from = end + 1;
    }
}

void LibraryView::forgetImages() {
    cards.clear();
    fetcher.clear();
    for (auto& [url, image] : images)
        image.stop->store(true);
    images.clear();
    wanted.clear();
    ahead.clear();
    focused.clear();
    focusedId.clear();
    waiting = false;
    grid->refresh();
    grid->forgetKept();
}

// MARK: Rows

void LibraryView::showGrid(bool on) {
    if (on == gridShown)
        return;
    const bool focused = isInside(Application::getCurrentFocus(), this);
    gridShown = on;
    menu->setVisibility(on ? Visibility::GONE : Visibility::VISIBLE);
    grid->setVisibility(on ? Visibility::VISIBLE : Visibility::GONE);
    // Hidden, the textures kept for a page back are not needed: their memory goes.
    if (!on)
        grid->forgetKept();
    if (focused)
        Application::giveFocus(getDefaultFocus());
}

void LibraryView::coverArrived(const std::string& url) {
    if (!gridShown) {
        // The list is asked again once, in the next frame, however many covers came.
        menuStale = true;
        return;
    }
    // Only the cards of the page that show this file are asked again.
    for (size_t i = 0; i < shown.count; i++)
        if (const library::Entry* entry = entryAt(onPage(i)); entry && entry->cover == url)
            grid->refresh(i);
}

size_t LibraryView::perPage() const { return prefs.grid ? kGridPage : kListPage; }

bool LibraryView::turnPage(int direction, bool back) {
    if (arranged.order.empty() || (direction < 0 ? shown.page == 0 : shown.page + 1 >= shown.pages))
        return false;
    const library::Page next = library::pageAt(arranged.order.size(), perPage(), shown.page + direction);
    selectedId = library::entryKey(loaded.catalog.entries[arranged.order[back ? next.first + next.count - 1 : next.first]]);
    // Numbers that came since the list was made hide their games now, between
    // pages: the page asked for is the one of the game it starts (or ends) with.
    if (prefs.hideFew > 0 && (arranged.spared > 0 || sourcesArranged != library::SourceFinder::instance().version())) {
        const std::vector<size_t> before = arranged.order;
        const size_t from = back ? next.first + next.count - 1 : next.first;
        arrange();
        std::unordered_set<size_t> listed(arranged.order.begin(), arranged.order.end());
        // That game hidden: the nearest one listed the way the user goes.
        for (size_t at = from; at < before.size(); direction > 0 ? at++ : at--) {
            if (listed.count(before[at])) {
                selectedId = library::entryKey(loaded.catalog.entries[before[at]]);
                break;
            }
            if (direction < 0 && at == 0)
                break;
        }
    }
    fill();
    return true;
}

void LibraryView::fill(bool reset) {
    const perflog::Scope timed(PERF_LIBRARY_FILL);
    const std::vector<library::Entry>& entries = loaded.catalog.entries;
    const bool any = !arranged.order.empty() && marker.marked().badges.size() == entries.size();
    const library::Place place = library::placeAfter(loaded.catalog, arranged, selectedId, perPage(), page, reset);
    page = place.page;
    shown = library::pageAt(arranged.order.size(), perPage(), page);
    linesStale = true;
    grid->refresh();
    if (any)
        selectedId = library::entryKey(entries[arranged.order[place.position]]);
    wantSources();

    if (any && prefs.grid) {
        showGrid(true);
        grid->setCount(shown.count);
        grid->select(place.position - shown.first, false);
        wantCovers();
        // The game selected when the page comes: its pictures too, with no move needed.
        focusSoon();
        applyActions();
        return;
    }

    showGrid(false);
    emptyNote = false;
    std::vector<RoomItem> rows;
    const auto words = [](const std::string& text, const std::string& placeholder = "") {
        return [text, placeholder] {
            RoomInfo info;
            info.placeholder = placeholder;
            info.text = text;
            return info;
        };
    };
    const std::string url = store.url();
    const auto urlRow = [&](const std::string& text, const std::string& placeholder = "") {
        rows.push_back({"url", {"catalog/url"_i18n, url.empty() ? "catalog/url_unset"_i18n : url},
                        "catalog/url_type"_i18n, [this] { askUrl(); }, nullptr, words(text, placeholder)});
    };
    const std::string ways = brls::getStr("catalog/empty_body", store.userFile());
    if (any) {
        // Only the rows of this page.
        rows.reserve(shown.count);
        for (size_t at = 0; at < shown.count; at++) {
            const size_t index = onPage(at);
            rows.push_back({library::entryKey(entries[index]),
                            {entries[index].title, "", rowValue(index), false, true},
                            actionHint(index),
                            [this, index] { act(index); },
                            nullptr,
                            [this, index] { return infoOf(index, false); }});
        }
    } else if (loading && entries.empty()) {
        rows.push_back({"loading", {"catalog/loading"_i18n, "", "", true}, "", nullptr, nullptr, words("")});
    } else if (loaded.source == library::Source::None) {
        // Nothing yet: the two ways to bring a catalog are the rows; the text of both comes under them.
        rows.push_back({"paste", {"catalog/paste_url"_i18n}, "catalog/url_type"_i18n,
                        [this] { askUrl(); }, nullptr, nullptr});
        rows.push_back({"card", {"catalog/use_card"_i18n}, "hints/ok"_i18n,
                        [this] { say(brls::getStr("catalog/card_path", store.userFile())); }, nullptr, nullptr});
        emptyNote = true;
    } else if (entries.empty() && loaded.problem != library::Problem::None) {
        const std::string why =
            problemText(loaded.problem) + "\n\n" +
            (loaded.source == library::Source::Url ? url : store.userFile());
        rows.push_back({"retry", {"catalog/retry"_i18n}, "", [this] { refreshAll(); }, nullptr,
                        words(why, "catalog/problem/title"_i18n)});
        urlRow(ways);
    } else if (entries.empty()) {
        const std::string none =
            loaded.catalog.ignored > 0 ? brls::getStr("catalog/no_games_ignored", loaded.catalog.ignored)
                                       : "catalog/no_games_body"_i18n;
        rows.push_back({"refresh", {"catalog/refresh"_i18n}, "",
                        [this] { refreshAll(); },
                        nullptr, words(none, "catalog/no_games"_i18n)});
        urlRow(ways);
    } else {
        // The search or the filter left nothing.
        const std::string none = !search.empty() ? brls::getStr("library/list/none", search)
                                 : prefs.fitsOnly ? "catalog/nothing_fits"_i18n
                                 : prefs.updatesOnly ? "catalog/nothing_updates"_i18n
                                                  : brls::getStr("catalog/nothing_few", prefs.hideFew);
        rows.push_back({"nothing", {"catalog/nothing"_i18n, "", "", true}, "", nullptr, nullptr, words(none)});
        if (!search.empty())
            rows.push_back({"clear", {"catalog/clear_search"_i18n, search}, "", [this] {
                                search.clear();
                                arrange();
                                fill(true);
                            }, nullptr, words(none)});
        if (prefs.fitsOnly || prefs.updatesOnly)
            rows.push_back({"all", {"catalog/show_all"_i18n}, "", [this] {
                                prefs.fitsOnly = false;
                                prefs.updatesOnly = false;
                                savePrefs();
                                arrange();
                                fill(true);
                            }, nullptr, words(none)});
        if (arranged.fewHidden > 0)
            rows.push_back({"few", {"catalog/show_few"_i18n}, "", [this] {
                                prefs.hideFew = 0;
                                savePrefs();
                                arrange();
                                fill(true);
                            }, nullptr, words(none)});
    }
    wantCovers();
    // New rows put the list on its first one, and it says so: the game to stand on is kept aside.
    const std::string wanted = selectedId;
    menu->setItems(std::move(rows));
    menu->raise(emptyNote ? kEmptyRaise : 0);
    if (emptyNote)
        menu->select("paste");
    if (any) {
        menu->select(wanted);
        selectedId = wanted;
        // The row kept is not a move: its pictures are asked here.
        focusSoon();
    }
    applyActions();
}

void LibraryView::applyActions() {
    const bool any = !arranged.order.empty();
    updateActionHint(BUTTON_Y, prefs.grid ? "catalog/view_list"_i18n : "catalog/view_grid"_i18n);
    setActionAvailable(BUTTON_Y, any);
    setActionAvailable(BUTTON_BACK, !loaded.catalog.entries.empty());
    setActionAvailable(BUTTON_START, !updating);
    setActionAvailable(BUTTON_LT, any && shown.page > 0);
    setActionAvailable(BUTTON_RT, any && shown.page + 1 < shown.pages);
    // Over the grid it is the sheet that opens them.
    setActionAvailable(BUTTON_LSB, !gridShown && detailsId == selectedId && !details.screenshots.empty());
    Application::getGlobalHintsUpdateEvent()->fire();
}

// MARK: Doing

void LibraryView::act(size_t index) {
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return;
    switch (actAt(index)) {
    case library::Act::Play:
        play(*entry);
        break;
    case library::Act::None:
        break;
    default:
        download(index);
    }
}

// The same way as from the room of the Switch. Opening it closes Equinox, and
// with it what transfers: said first, as before a stream.
void LibraryView::play(const library::Entry& entry) {
    std::shared_ptr<bool> token = alive;
    transfers::warnThen("switch/pause_warning", [this, token, id = entry.titleId, title = entry.title] {
        if (!*token)
            return;
        // Gone from the console since it was read: said there, and the badges are read again.
        openSwitchGame(id, title, token, [this](bool here) {
            if (!here)
                readConsole();
        });
    });
}

void LibraryView::download(size_t index) {
    const library::Entry* entry = entryAt(index);
    if (!entry)
        return;
    // A file of a file source: read from its address, no torrent in the way.
    if (entry->titleId && !torrentOf(*entry)) {
        const std::vector<const library::files::IndexFile*> files = fileMatches.of(entry->titleId);
        if (files.size() == 1)
            queueFile(*files[0]);
        else if (!files.empty())
            openFileChoice(entry->title, files);
        if (!files.empty())
            return;
    }
    // Only details: no link to download, and nothing to read again for one.
    if (entry->id.empty())
        return;
    const TorrentStatus* torrent = torrentOf(*entry);
    if (!torrent) {
        // The link is in the file. Gone from there: the file is another one, and is read again.
        const std::string magnet = detailsOf(*entry).magnet;
        if (!magnet.empty())
            DownloadSheet::openMagnet(entry->title, magnet);
        else if (!loading)
            load(false);
        return;
    }
    // In the queue already: a link that still waits for its files goes back
    // to the sheet; anything else is followed in the downloads room.
    if (torrent->state == TorrentState::Choosing) {
        DownloadSheet::openQueued(entry->id);
        return;
    }
    const std::string id = entry->id;
    LibrarySheet::close([id] { HomeView::showDownload(TorrentRows::keyOf(id)); });
}


// Ready when Download is pressed: the sheet's game, the focused one, then the
// page in its order once its covers are here. One in the queue asks for its own.
void LibraryView::wantTorrents() {
    std::vector<TorrentService::PrefetchItem> items;
    const auto add = [&](const library::Entry* entry, bool sheet) {
        if (!entry || entry->id.empty() || torrentOf(*entry))
            return;
        for (const TorrentService::PrefetchItem& item : items)
            if (item.id == entry->id)
                return;
        TorrentService::PrefetchItem item;
        item.id = entry->id;
        item.sheet = sheet;
        item.details = [file = loaded.file, game = *entry](std::string& magnet, std::vector<uint8_t>& info) {
            library::Details details;
            if (!library::readDetails(file, game, details))
                return false;
            if (details.infoDictRefused)
                emu::liblog::note("prefetch {}: the catalog's info_dict is not this torrent's, or not usable",
                                  game.id.substr(0, 8));
            magnet = std::move(details.magnet);
            info = std::move(details.infoDict);
            return true;
        };
        items.push_back(std::move(item));
    };
    const library::Entry* selected = selectedEntry();
    if (LibrarySheet::isOpen())
        add(selected, true);
    if (!waiting) {
        add(selected, false);
        for (size_t i = 0; !arranged.order.empty() && i < shown.count; i++)
            add(entryAt(onPage(i)), false);
    }
    TorrentService::instance().prefetch(std::move(items));
}

void LibraryView::openDetails() {
    const library::Entry* entry = selectedEntry();
    if (!entry)
        return;
    // Its pictures first; the next page's covers wait while the sheet is open.
    focus(*entry);
    aheadHeld = true;
    fetcher.holdAhead(true);
    std::shared_ptr<bool> token = alive;
    LibrarySheet::open(
        [this, token] { return *token ? sheetOf(indexOf(selectedId)) : LibrarySheet::Content{}; },
        [this, token] {
            if (*token)
                act(indexOf(selectedId));
        },
        [this, token](int direction) {
            if (!*token || !gridShown)
                return;
            // Past the first or the last card of the page: the page next to it.
            const size_t at = grid->index();
            if (direction < 0 ? at > 0 : at + 1 < grid->count())
                grid->select(at + direction);
            else if (!turnPage(direction, direction < 0))
                return;
            if (const library::Entry* next = selectedEntry())
                focus(*next);
        },
        [this, token] {
            if (*token)
                openShots();
        });
    wantTorrents();
}

// Every screenshot the catalog names, in its order: the ones not on the card
// yet are downloaded as the room downloads any picture, and one that fails
// is said on the screen, with the next still a step away.
void LibraryView::openShots() {
    const library::Entry* entry = selectedEntry();
    if (!entry)
        return;
    const std::vector<std::string> urls = detailsOf(*entry).screenshots;
    // One that failed before is tried again each time they are opened.
    for (const std::string& url : urls)
        if (const auto found = images.find(url); found != images.end() && found->second.state == Image::Failed)
            images.erase(found);
    std::shared_ptr<bool> token = alive;
    LibraryShots::open(urls.size(), [this, token, urls](size_t index) {
        LibraryShots::Shot shot;
        shot.state = LibraryShots::State::Failed;
        if (!*token || index >= urls.size())
            return shot;
        want(urls[index], kImageTimeout, library::ImagePriority::Now);
        const auto found = images.find(urls[index]);
        if (found == images.end())
            return shot;
        shot.state = found->second.state == Image::Here     ? LibraryShots::State::Here
                     : found->second.state == Image::Asked ? LibraryShots::State::Coming
                                                           : LibraryShots::State::Failed;
        shot.path = found->second.path;
        return shot;
    });
}

void LibraryView::openOptions(size_t selected) {
    std::vector<OptionsSheet::Item> items;
    // A submenu gives back to this sheet, with the cursor on the row that opened it.
    std::shared_ptr<bool> token = alive;
    auto backTo = [this, token](size_t row) {
        return std::function<void()>([this, token, row] {
            if (*token)
                openOptions(row);
        });
    };
    const bool any = !loaded.catalog.entries.empty();
    // A plays an installed game: its download and its place among the favorites are here.
    const size_t index = indexOf(selectedId);
    if (const library::Entry* entry = entryAt(index); entry && actAt(index) == library::Act::Play) {
        const SwitchFavorite favorite{entry->titleId, entry->title};
        // Still in the queue, downloaded: it is there that it is taken out or installed again.
        // Only details, with no magnet: there is no download to offer.
        if (!entry->id.empty())
            items.push_back({torrentOf(*entry) ? "catalog/see_downloads"_i18n : "catalog/download_again"_i18n,
                             [this, index] { download(index); }, entry->title});
        items.push_back({Settings::instance().is_switch_favorite(favorite.id) ? "app_list/unstar"_i18n
                                                                              : "app_list/star"_i18n,
                         [favorite] { Settings::instance().toggle_switch_favorite(favorite); }, entry->title});
    }
    // What is shown: the order, the filters, and the search to clear.
    items.push_back(OptionsSheet::Item::heading("catalog/group_show"_i18n));
    const size_t sortRow = items.size();
    items.push_back({"catalog/sort/title"_i18n, [this, sortRow, backTo] { openSort(backTo(sortRow)); },
                     brls::getStr(sortKey(prefs.sort)), !any});
    items.push_back({"catalog/fits_only"_i18n,
                     [this] {
                         prefs.fitsOnly = !prefs.fitsOnly;
                         savePrefs();
                         arrange();
                         fill(true);
                     },
                     prefs.fitsOnly ? "catalog/on"_i18n : "catalog/off"_i18n, !any});
    items.push_back({"catalog/updates_only"_i18n,
                     [this] {
                         prefs.updatesOnly = !prefs.updatesOnly;
                         savePrefs();
                         arrange();
                         fill(true);
                     },
                     prefs.updatesOnly ? "catalog/on"_i18n : "catalog/off"_i18n, !any});
    if (!search.empty())
        items.push_back({"catalog/clear_search"_i18n,
                         [this] {
                             search.clear();
                             arrange();
                             fill(true);
                         },
                         search});

    // The two kinds of source, and the update of both: Tinfoil reads files, torrent reads the catalog.
    items.push_back(OptionsSheet::Item::heading("catalog/group_sources"_i18n));
    std::string tinfoil = fileSources.urls.empty()
                              ? "catalog/url_unset"_i18n
                              : fileSources.urls.size() == 1
                                  ? "catalog/file_sources_one"_i18n
                                  : brls::getStr("catalog/file_sources_count", std::to_string(fileSources.urls.size()));
    if (!fileSources.urls.empty() && fileReadAt > 0)
        tinfoil += " · " + brls::getStr("catalog/read_at", ageText(fileReadAt));
    const size_t tinfoilRow = items.size();
    items.push_back({"catalog/tinfoil_sources"_i18n,
                     [this, tinfoilRow, backTo] { openFileSources(backTo(tinfoilRow)); }, tinfoil});
    const std::string from = loaded.source == library::Source::Url    ? "catalog/from/url"_i18n
                             : loaded.source == library::Source::Card ? "catalog/from/card"_i18n
                                                                      : "";
    const std::string stats = store.statsUrl().empty() ? "catalog/stats_off"_i18n : "catalog/stats_on"_i18n;
    const size_t torrentRow = items.size();
    items.push_back({"catalog/torrent_sources"_i18n,
                     [this, torrentRow, backTo] { openTorrentSources(backTo(torrentRow)); },
                     from.empty() ? stats : from + " · " + stats});
    items.push_back({"catalog/refresh_all"_i18n, [this] { refreshAll(); },
                     updating ? "catalog/updating"_i18n : "", updating});

    items.push_back(OptionsSheet::Item::heading("catalog/group_maintenance"_i18n));
    items.push_back({"catalog/clear_images"_i18n,
                     [this] {
                         std::shared_ptr<bool> token = alive;
                         brls::async([this, token] {
                             library::Store().clearImages();
                             brls::sync([this, token] {
                                 if (!*token)
                                     return;
                                 forgetImages();
                                 Application::notify("catalog/images_cleared"_i18n);
                                 fill();
                                 if (const library::Entry* entry = selectedEntry(); entry && !gridShown)
                                     focus(*entry);
                             });
                         });
                     },
                     brls::getStr("catalog/clear_images_sub", torrentSizeText(library::kMaxImageCache))});
    OptionsSheet::open("catalog/options"_i18n, std::move(items), selected);
}

void LibraryView::openSort(std::function<void()> onBack) {
    std::vector<OptionsSheet::Item> items;
    for (int i = 0; i <= static_cast<int>(library::Sort::SourcesMost); i++) {
        const library::Sort sort = static_cast<library::Sort>(i);
        items.push_back({brls::getStr(sortKey(sort)), [this, sort] {
                             prefs.sort = sort;
                             savePrefs();
                             arrange();
                             fill(true);
                         }});
    }
    OptionsSheet::open("catalog/sort/title"_i18n, std::move(items), static_cast<size_t>(prefs.sort),
                       std::move(onBack));
}

// Off, or a few limits; one set from the browser that is none of them is offered too.
void LibraryView::openHideFew(std::function<void()> onBack) {
    std::vector<int> limits = {0, 1, 2, 3, 5, 10};
    if (std::find(limits.begin(), limits.end(), prefs.hideFew) == limits.end()) {
        limits.push_back(prefs.hideFew);
        std::sort(limits.begin(), limits.end());
    }
    std::vector<OptionsSheet::Item> items;
    size_t selected = 0;
    for (size_t i = 0; i < limits.size(); i++) {
        const int limit = limits[i];
        if (limit == prefs.hideFew)
            selected = i;
        items.push_back({limit > 0 ? brls::getStr("catalog/hide_few_up_to", limit) : "catalog/off"_i18n,
                         [this, limit] {
                             prefs.hideFew = limit;
                             savePrefs();
                             arrange();
                             fill(true);
                         }});
    }
    OptionsSheet::open("catalog/hide_few_seeds"_i18n, std::move(items), selected, std::move(onBack));
}

void LibraryView::openSearch() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token)
                return;
            search = trimmed(text);
            arrange();
            fill(true);
        },
        "catalog/search"_i18n, "", 64, search, 0);
}

void LibraryView::askUrl() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token)
                return;
            std::string url;
            if (!library::typedUrl(text, url)) {
                say("catalog/url_invalid"_i18n);
                return;
            }
            if (!store.setUrl(url)) {
                say("catalog/url_not_saved"_i18n);
                return;
            }
            catalogChanged();
        },
        "catalog/url"_i18n, "catalog/url_hint"_i18n, library::kMaxUrl, store.url(), 0);
}

void LibraryView::catalogChanged() {
    // With no copy of the new one, this is its first load.
    loaded = {};
    marker = {};
    arranged = {};
    byId.clear();
    selectedId.clear();
    page = 0;
    fill();
    load(false);
}

void LibraryView::askStatsUrl() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token)
                return;
            std::string url;
            if (!library::typedUrl(text, url)) {
                say("catalog/url_invalid"_i18n);
                return;
            }
            if (!store.setStatsUrl(url)) {
                say("catalog/url_not_saved"_i18n);
                return;
            }
            // The catalog again, from its copy: the new statistics come with it.
            load(false);
        },
        "catalog/stats_url"_i18n, "catalog/stats_url_hint"_i18n, library::kMaxUrl, store.statsUrl(), 0);
}

// The files of every source, read on a thread of its own (LibraryFiles.hpp collect): each index
// from the server when `fetch`, else from the last good copy. Only the newest read is shown.
void LibraryView::readFileSources(bool fetch) {
    std::shared_ptr<bool> token = alive;
    std::shared_ptr<std::atomic<bool>> stop = std::make_shared<std::atomic<bool>>(false);
    if (fileStop)
        fileStop->store(true);
    fileStop = stop;
    fileBusy = fetch && !fileSources.urls.empty();
    const std::vector<std::string> urls = fileSources.urls;
    const std::string folder = library::folder();
    brls::async([this, token, stop, urls, folder, fetch] {
        // The time shown is the read only when every index answered; a copy kept is not a read.
        bool allRead = true;
        const library::files::Matches matches = library::files::collect(
            urls, [&folder, fetch, &stop, &allRead](const std::string& url, std::string& json) {
                bool fresh = false;
                const bool ok = library::files::loadIndex(folder, url, fetch, stop.get(), json, &fresh);
                allRead = allRead && fresh;
                return ok;
            });
        const bool read = fetch && allRead && !urls.empty();
        brls::sync([this, token, stop, matches, read] {
            if (!*token || stop != fileStop)
                return;
            fileMatches = matches;
            fileBusy = false;
            if (read)
                fileReadAt = std::time(nullptr);
            listFileGames();
            remark(true);
            arrange(true);
            fill();
        });
    });
}

// Every update the user starts goes through here, so none of them is left reading the old copy.
void LibraryView::refreshAll() {
    readFileSources(true);
    load(true);
}

bool LibraryView::saveFileSources() {
    std::error_code ignored;
    std::filesystem::create_directories(library::folder() + "/cache", ignored);
    // Pending counts as saved: the new list is in the copy, and the next read takes it.
    if (library::files::saveSources(library::folder() + "/cache/file_sources.json", fileSources) !=
        library::files::SaveResult::Unchanged)
        return true;
    Application::notify("catalog/file_not_saved"_i18n);
    return false;
}

// The games that only a file source lists are entries of the catalog, so the grid, the search
// and "Show every game" meet them as the rest. Their keys are made again here.
void LibraryView::listFileGames() {
    library::addFileGames(loaded.catalog, library::files::gamesOf(fileMatches));
    byId.clear();
    byId.reserve(loaded.catalog.entries.size());
    for (size_t i = 0; i < loaded.catalog.entries.size(); i++)
        byId[library::entryKey(loaded.catalog.entries[i])] = i;
    detailsId.clear();
}

// The Tinfoil sources: add an index, show only the games with a file, read the indexes again, and tap
// an address to take it out. Each address tells how many files it has.
void LibraryView::openFileSources(std::function<void()> onBack) {
    std::vector<OptionsSheet::Item> items;
    items.push_back({"catalog/file_add"_i18n, [this] { askFileSource(); }, ""});
    // On means only the games with a file: the opposite of showAll, so the label reads true.
    items.push_back({"catalog/file_show_all"_i18n,
                     [this] {
                         fileSources.showAll = !fileSources.showAll;
                         saveFileSources();
                         arrange(true);
                         fill(true);
                     },
                     fileSources.showAll ? "catalog/off"_i18n : "catalog/on"_i18n, fileSources.urls.empty()});
    items.push_back({"catalog/file_refresh"_i18n,
                     [this] { refreshAll(); },
                     fileBusy ? "catalog/updating"_i18n
                              : fileReadAt > 0 ? brls::getStr("catalog/read_at", ageText(fileReadAt))
                                               : "",
                     fileSources.urls.empty()});
    for (size_t i = 0; i < fileSources.urls.size(); i++) {
        const std::string id = library::files::sourceIdOf(fileSources.urls[i]);
        size_t found = 0;
        for (const library::files::IndexFile& file : fileMatches.all())
            if (file.source == id)
                found++;
        items.push_back({library::files::redact(fileSources.urls[i]),
                         [this, i] {
                             if (i >= fileSources.urls.size())
                                 return;
                             const std::string gone = fileSources.urls[i];
                             fileSources.urls.erase(fileSources.urls.begin() + static_cast<std::ptrdiff_t>(i));
                             if (!saveFileSources()) {
                                 // Not removed: it is still on the card, and the list says so.
                                 fileSources.urls.insert(fileSources.urls.begin() + static_cast<std::ptrdiff_t>(i), gone);
                                 return;
                             }
                             readFileSources(false);
                             Application::notify("catalog/file_removed"_i18n);
                         },
                         brls::getStr("catalog/file_source_sub", std::to_string(found))});
    }
    OptionsSheet::open("catalog/tinfoil_sources"_i18n, std::move(items), 0, std::move(onBack));
}

// The torrent sources: the catalog and its statistics, and how few seeds hide a game.
// B goes back to onBack; when hide-few returns here, the cursor is on its row again.
void LibraryView::openTorrentSources(std::function<void()> onBack, size_t selected) {
    std::vector<OptionsSheet::Item> items;
    std::shared_ptr<bool> token = alive;
    const std::string url = store.url();
    items.push_back({"catalog/catalog_url"_i18n, [this] { askUrl(); }, url.empty() ? "catalog/url_unset"_i18n : url});
    const std::string statsUrl = store.statsUrl();
    items.push_back({"catalog/stats_url"_i18n, [this] { askStatsUrl(); },
                     statsUrl.empty() ? "catalog/url_unset"_i18n : statsUrl});
    const size_t hideRow = items.size();
    items.push_back({"catalog/hide_few_seeds"_i18n,
                     [this, hideRow, token, onBack] {
                         openHideFew([this, hideRow, token, onBack] {
                             if (*token)
                                 openTorrentSources(onBack, hideRow);
                         });
                     },
                     prefs.hideFew > 0 ? std::to_string(prefs.hideFew) : "catalog/off"_i18n});
    OptionsSheet::open("catalog/torrent_sources"_i18n, std::move(items), selected, std::move(onBack));
}

void LibraryView::askFileSource() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token)
                return;
            std::string url;
            if (!library::typedUrl(text, url)) {
                say("catalog/url_invalid"_i18n);
                return;
            }
            if (fileSources.urls.size() >= library::files::kMaxSourceUrls) {
                say(brls::getStr("catalog/file_limit", std::to_string(library::files::kMaxSourceUrls)));
                return;
            }
            if (std::find(fileSources.urls.begin(), fileSources.urls.end(), url) != fileSources.urls.end()) {
                say("catalog/file_duplicate"_i18n);
                return;
            }
            fileSources.urls.push_back(url);
            if (!saveFileSources()) {
                fileSources.urls.pop_back();  // the list stays what the card has
                return;
            }
            readFileSources(true);
        },
        "catalog/file_add"_i18n, "catalog/file_add_hint"_i18n, library::kMaxUrl, "", 0);
}

// Queued the way the other downloads are: DownloadService runs it, waits its turn, and
// the Downloads room shows it.
void LibraryView::queueFile(const library::files::IndexFile& file) {
    if (DownloadService::instance().submit(library::files::task(file)))
        Application::notify(brls::getStr("catalog/file_queued", file.name));
    else
        Application::notify("catalog/file_not_queued"_i18n);
}

// Several files of one game (versions, formats): the user picks one, newest first.
void LibraryView::openFileChoice(const std::string& title, const std::vector<const library::files::IndexFile*>& files) {
    std::vector<OptionsSheet::Item> items;
    for (const library::files::IndexFile* file : files) {
        const library::files::IndexFile copy = *file;  // the matches may be read again
        items.push_back({copy.name, [this, copy] { queueFile(copy); }, torrentSizeText(copy.size)});
    }
    OptionsSheet::open(title + "  ·  " + "catalog/file_choose"_i18n, std::move(items));
}

void LibraryView::toggleView() {
    prefs.grid = !prefs.grid;
    savePrefs();
    fill();
    if (!gridShown)
        if (const library::Entry* entry = selectedEntry())
            focus(*entry);
}

void LibraryView::savePrefs() {
    if (!store.setPrefs(prefs))
        Application::notify("catalog/prefs_not_saved"_i18n);
}

void LibraryView::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                       FrameContext* ctx) {
    const perflog::Scope timed(PERF_LIBRARY_DRAW);
    const Clock::time_point now = Clock::now();
    // An address saved from the browser while a sheet was open: the focus is
    // back in the room. After this frame, not in the middle of drawing it.
    if ((urlPending >= 0 || fewPending || fileSourcesPending) && isInside(Application::getCurrentFocus(), this)) {
        const int url = urlPending;
        const bool few = fewPending;
        const bool files = fileSourcesPending;
        urlPending = -1;
        fewPending = false;
        fileSourcesPending = false;
        std::shared_ptr<bool> token = alive;
        brls::sync([this, token, url, few, files] {
            if (!*token)
                return;
            // A sheet opened in the frame between: pending again.
            if (!isInside(Application::getCurrentFocus(), this)) {
                urlPending = std::max(urlPending, url);
                fewPending = fewPending || few;
                fileSourcesPending = fileSourcesPending || files;
                return;
            }
            // A new catalog is listed with the new limit already.
            if (url >= 0)
                applyUrl(url == 1);
            if (few && url != 1)
                applyFew();
            if (files)
                applyFileSources();
        });
    }
    if (consoleStale && now - lastConsole >= kConsoleEvery)
        readConsole();
    if (stale && now - lastRead >= kRefreshEvery)
        remark(false);
    if (menuStale) {
        menuStale = false;
        menu->refresh();
    }
    if (waiting)
        waitForCovers();
    // The sheet closed: the next page's covers go on.
    if (const bool held = LibrarySheet::isOpen(); held != aheadHeld) {
        aheadHeld = held;
        fetcher.holdAhead(held);
        wantTorrents();
    }
    // A tracker answered: the cards and the details say it.
    // A file list came or failed: the same.
    if (const unsigned version = library::SourceFinder::instance().version(),
        fetched = TorrentService::instance().prefetchVersion();
        version != sourcesSeen || fetched != prefetchSeen) {
        sourcesSeen = version;
        if (fetched != prefetchSeen)
            fileLists = TorrentService::instance().prefetchStates();
        prefetchSeen = fetched;
        refreshFetch();
    }
    Box::draw(vg, x, y, width, height, style, ctx);

    if (linesStale || now - linesAt >= std::chrono::seconds(1)) {
        linesStale = false;
        linesAt = now;
        const std::string top = topLine(), page = pageText();
        // The updating status has its place at the right end of the line, kept whether it shows or
        // not: the count is cut short of it, and does not move when it comes.
        const float lineWidth = gridShown ? look::kWidth - 2 * kLeft : kListTopWidth;
        const std::string status = "catalog/updating"_i18n;
        const float room = lineWidth - look::measure(vg, status, 20, look::textFont()) - kStatusGap;
        topDrawn = top.empty() ? "" : look::elided(vg, top, 20, look::textFont(), room);
        updateDrawn = updating ? status : "";
        const size_t at = loaded.catalog.entries.empty() ? std::string::npos : top.find(page);
        pageLeft = at == std::string::npos ? 0 : look::measure(vg, top.substr(0, at), 20, look::textFont());
        pageWidth = at == std::string::npos ? 0 : look::measure(vg, page, 20, look::textFont());
        const std::string foot = footLine();
        footDrawn = foot.empty() ? "" : look::elided(vg, foot, 20, look::textFont(), look::kWidth - 2 * kLeft);
    }
    const NVGcolor ink = look::colorsOf(look::current()).ink;
    if (!topDrawn.empty())
        look::text(vg, topDrawn, x + kLeft, y + kTopLine, 20, look::textFont(), a(look::fade(ink, 0.85f)));
    if (!updateDrawn.empty()) {
        const float lineWidth = gridShown ? look::kWidth - 2 * kLeft : kListTopWidth;
        look::text(vg, updateDrawn, x + kLeft + lineWidth - look::measure(vg, updateDrawn, 20, look::textFont()),
                   y + kTopLine, 20, look::textFont(), a(look::fade(ink, 0.85f)));
    }
    if (!footDrawn.empty())
        look::text(vg, footDrawn, x + kLeft, y + kFootLine, 20, look::textFont(), a(look::fade(ink, 0.8f)));
    drawEmptyNote(vg, x, y);
    // The name of the game selected, whole: it sits on the wall under the grid. Smaller only when
    // the name would not fit at 24px; a name too long for that is cut at the edge.
    if (gridShown && grid->index() < shown.count) {
        if (const library::Entry* entry = entryAt(onPage(grid->index()))) {
            const float wide = look::kWidth - 2 * kLeft;
            const float size = look::measure(vg, entry->title, 24, look::boldFont()) <= wide ? 24 : 20;
            look::text(vg, look::elided(vg, entry->title, size, look::boldFont(), wide), x + kLeft,
                       y + look::kFloor - 14, size, look::boldFont(), a(ink));
        }
    }
    drawCoversNote(vg, x, y);
}

#endif // EQX_EMU_UI
