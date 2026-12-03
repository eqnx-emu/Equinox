//
//  console_shelf_view.cpp
//  Equinox
//

#include "console_shelf_view.hpp"
#include "console_card.hpp"
#include "options_sheet.hpp"

#if defined(EQX_EMU_UI)

#include "Settings.hpp"
#include "bold_label.hpp"
#include "download_service.hpp"
#include "emu/CoverName.hpp"
#include "emu/CoverStore.hpp"
#include "emu/EmuLauncher.hpp"
#include "emu/PathUtf8.hpp"
#include "game_data_queue.hpp"
#include "game_details_panel.hpp"
#include "game_list_panel.hpp"
#include "game_row_cell.hpp"
#include "helper.hpp"
#include "library_widgets.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <system_error>

using namespace brls;
using namespace brls::literals;

namespace {
// Before playing, the downloads get this long to stop (checked every
// kStopPollMs on the UI thread).
constexpr int kStopPollMs = 100;
constexpr int kAmbientOutMs = 150;
constexpr int kAmbientSettleMs = 600;
// Holding the stick moves the list several games a second: the details
// follow once it slows down. A move this soon after the last one waits
// kDetailsSettleMs (restarted by each move) before the details change.
constexpr brls::Time kDetailsBurstUs = 150000;
constexpr int kDetailsSettleMs = 120;
constexpr int kStopPolls = 50;
// Rows on each side of the focused game whose covers go first.
constexpr size_t kVisibleCoverRows = 12;
constexpr int kCoverPriorityMs = 250;

NVGcolor themeColor(const std::string& name) {
    return Application::getTheme().getColor(name);
}

bool isInside(View* view, View* ancestor) {
    for (View* v = view; v; v = v->hasParent() ? v->getParent() : nullptr)
        if (v == ancestor)
            return true;
    return false;
}

bool fileExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(emu::fromUtf8(path), ec);
}

// A tap on a row picks the game; only a tap on the picked one plays.
constexpr brls::Time kTapPlayUsec = 350000;

std::string existingFile(const std::string& path) {
    return fileExists(path) ? path : std::string();
}

// Pool thread. Loaded once per run and never freed: a game's data task may
// still be reading it after its shelf has closed.
std::shared_ptr<const emu::GameDb> loadGameDb(const emu::Console& console) {
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const emu::GameDb>> loaded;
    std::lock_guard<std::mutex> lock(mutex);
    std::shared_ptr<const emu::GameDb>& db = loaded[console.slug];
    if (!db) {
        auto fresh = std::make_shared<emu::GameDb>();
        if (!fresh->loadFile(emu::gameDbPath(console)))
            brls::Logger::warning("ConsoleShelf: no game database for {}", console.slug);
        db = fresh;
    }
    return db;
}

const emu::GameInfo* infoIn(const emu::GameDb* gameDb, const ConsoleShelfView::Game& game) {
    if (!gameDb || !game.hasData || !game.meta.identified)
        return nullptr;
    return gameDb->find(game.meta.crc);
}

emu::LibraryItem makeItem(const emu::GameDb* gameDb, const ConsoleShelfView::Game& game) {
    emu::LibraryItem item;
    const bool canonical = game.hasData && !game.meta.canonical.empty();
    item.name = emu::displayName(canonical ? game.meta.canonical : game.rom.title);
    if (item.name.empty())
        item.name = game.rom.title;
    if (const emu::GameInfo* info = infoIn(gameDb, game)) {
        item.year = info->year;
        item.genre = info->genre;
    }
    if (game.hasData) {
        if (item.year <= 0)
            item.year = game.meta.year;
        if (item.genre.empty())
            item.genre = game.meta.genre;
    }
    return item;
}

// Nothing downloaded yet, or an image still to be looked for.
bool needsData(const ConsoleShelfView::Game& game) {
    return !game.hasData || emu::imagesPending(game.meta);
}

void readCoverState(const emu::ConsolePaths& where, ConsoleShelfView::Game& game) {
    game.hasCover = fileExists(emu::coverPath(where, game.rom.title));
    game.missed = !game.hasCover && emu::coverMissed(where, game.rom.title,
                                                      DownloadService::instance().coverVersion());
}

// Off the UI thread: the game's data, when it still describes the ROM.
void readGameData(const emu::ConsolePaths& where, ConsoleShelfView::Game& game) {
    game.snapPath = existingFile(emu::thumbPath(where, emu::ThumbKind::Snap, game.rom.title));
    game.titlePath = existingFile(emu::thumbPath(where, emu::ThumbKind::Title, game.rom.title));
    game.hasData = false;
    game.meta = {};
    uint64_t size = 0;
    int64_t mtime = 0;
    emu::GameMeta meta;
    if (emu::romStat(game.rom.path, size, mtime) &&
        emu::loadMeta(emu::metaPath(where, game.rom.title), meta) &&
        emu::metaFresh(meta, size, mtime)) {
        game.hasData = true;
        game.meta = std::move(meta);
    }
}

struct LaunchRequest {
    const emu::Console* console;
    emu::RomEntry rom;
    emu::Origin origin;
    int filter;
    std::shared_ptr<bool> alive;
    std::function<void()> onFail;
    Dialog* loader = nullptr;
    std::shared_ptr<bool> stopped = std::make_shared<bool>(false);
};

void launchWhenIdle(std::shared_ptr<LaunchRequest> request, int attempt);

void finishLaunch(std::shared_ptr<LaunchRequest> request) {
    if (!*request->alive) {
        DownloadService::instance().resumeAll();
        return;
    }
    if (emu::launchRom(*request->console, request->rom, request->origin,
                       request->filter))
        return; // quitting: the saved queue resumes on the next start
    DownloadService::instance().resumeAll();
    if (request->onFail)
        request->onFail();
}

void launchWhenIdle(std::shared_ptr<LaunchRequest> request, int attempt) {
    if (*request->stopped) {
        if (Dialog* loader = request->loader) {
            request->loader = nullptr;
            loader->close([request] { finishLaunch(request); });
        } else {
            finishLaunch(request);
        }
        return;
    }

    if (attempt >= kStopPolls) {
        brls::Logger::warning("Launch: downloads did not stop");
        DownloadService::instance().resumeAll();
        auto giveUp = [request] {
            if (!*request->alive)
                return;
            Application::notify("emu/try_again"_i18n);
            if (request->onFail)
                request->onFail();
        };
        if (Dialog* loader = request->loader) {
            request->loader = nullptr;
            loader->close(giveUp);
        } else {
            giveUp();
        }
        return;
    }

    // From the second look: stopping usually takes less than one poll.
    if (attempt == 1) {
        request->loader = createLoadingDialog("emu/opening"_i18n);
        request->loader->open();
    }
    brls::delay(kStopPollMs, [request, attempt] {
        launchWhenIdle(request, attempt + 1);
    });
}

std::string joinExtensions(const std::vector<std::string>& extensions) {
    std::string text;
    for (const std::string& ext : extensions)
        text += (text.empty() ? "" : ", ") + ext;
    return text;
}
} // namespace

void launchWhenCoversIdle(const emu::Console& console, const emu::RomEntry& rom,
                          emu::Origin origin, int filter,
                          std::shared_ptr<bool> alive,
                          std::function<void()> onFail) {
    auto request = std::make_shared<LaunchRequest>(LaunchRequest{
        &console, rom, origin, filter, std::move(alive), std::move(onFail)});
    std::shared_ptr<bool> stopped = request->stopped;
    DownloadService::instance().suspend([stopped] { *stopped = true; });
    launchWhenIdle(request, 0);
}

ConsoleShelfView::ConsoleShelfView(const emu::Console& console,
                                   const std::string& selectRom)
    : consoleRef(console), paths(emu::pathsFor(console)),
      restoreRom(selectRom) {
    setAxis(Axis::COLUMN);
    setJustifyContent(JustifyContent::CENTER);
    setAlignItems(AlignItems::STRETCH);
    setFocusable(true);
    setHideHighlight(true);
    getAppletFrameItem()->title = console.name;

    library = new Box(Axis::ROW);
    library->setGrow(1);
    library->setAlignItems(AlignItems::STRETCH);
    listPanel = new GameListPanel(console);
    listPanel->hideShortcutHints();
    listPanel->bindRow = [this](GameRowCell& cell, size_t index) { bindRow(cell, index); };
    listPanel->onFocusGame = [this](std::optional<size_t> index) {
        onCurrent(index);
    };
    listPanel->onDownloadAll = [this] { downloadAll(); };
    listPanel->onRetry = [this] { retryStopped(); };
    listPanel->onCancel = [this] { cancelData(); };
    library->addView(listPanel);
    detailsPanel = new GameDetailsPanel();
    detailsPanel->onDownload = [this] {
        if (current && shownIndex == current)
            download(*current);
    };
    library->addView(detailsPanel);
    library->setVisibility(Visibility::GONE);
    addView(library);

    loading = new Box(Axis::COLUMN);
    loading->setGrow(1);
    loading->setAlignItems(AlignItems::CENTER);
    loading->setJustifyContent(JustifyContent::CENTER);
    auto* spinner = new ProgressSpinner(ProgressSpinnerSize::LARGE);
    spinner->View::setSize(Size(92, 92));
    loading->addView(spinner);
    auto* loadingLabel = new Label();
    loadingLabel->setFontSize(20);
    loadingLabel->setMarginTop(16);
    loadingLabel->setTextColor(themeColor("equinox/muted"));
    loadingLabel->setText("emu/scanning"_i18n);
    loading->addView(loadingLabel);
    loading->setVisibility(Visibility::GONE);
    addView(loading);

    // No games yet: where to put them.
    empty = new Box(Axis::COLUMN);
    empty->setAlignItems(AlignItems::CENTER);
    empty->setMarginTop(40);
    empty->setFocusable(true);
    empty->setHideHighlight(true);

    auto* emptyTitle = new BoldLabel();
    emptyTitle->setFontSize(26);
    emptyTitle->setText("emu/empty_title"_i18n);
    empty->addView(emptyTitle);

    auto* emptyBody = new Label();
    emptyBody->setFontSize(18);
    emptyBody->setMarginTop(16);
    emptyBody->setHorizontalAlign(HorizontalAlign::CENTER);
    emptyBody->setTextColor(themeColor("equinox/muted"));
    emptyBody->setText(
        brls::getStr("emu/empty_body", joinExtensions(console.extensions)));
    empty->addView(emptyBody);

    auto* emptyPath = new BoldLabel();
    emptyPath->setFontSize(22);
    emptyPath->setMarginTop(12);
    emptyPath->setTextColor(themeColor("equinox/status_on"));
    emptyPath->setText(paths.roms + "/");
    empty->addView(emptyPath);

    auto* emptyCovers = new Label();
    emptyCovers->setFontSize(18);
    emptyCovers->setMarginTop(16);
    emptyCovers->setTextColor(themeColor("equinox/muted"));
    emptyCovers->setText("emu/empty_covers"_i18n);
    empty->addView(emptyCovers);

    empty->registerAction("emu/rescan_short"_i18n, BUTTON_Y, [this](View*) {
        announceScan = true;
        rescan(emu::RescanFrom::EmptyShelf);
        return true;
    });
    empty->setVisibility(Visibility::GONE);
    addView(empty);

    registerAction("emu/more_options"_i18n, BUTTON_X, [this](View*) {
        openMore();
        return true;
    });
    registerAction("app_list/star"_i18n, BUTTON_Y, [this](View*) {
        if (!current)
            return true;
        const emu::RomEntry& rom = games[*current].rom;
        Settings::instance().toggle_local_favorite(
            {consoleRef.slug, rom.fileName, rom.title});
        applyActions();
        return true;
    });
    registerAction("emu/rescan"_i18n, BUTTON_LT, [this](View*) {
        announceScan = true;
        rescan(emu::RescanFrom::Shortcut);
        return true;
    }, true);
    applyActions();

    coverToken = DownloadService::instance().subscribe(
        [this](const DlEvent& event) { coverEvent(event); });

    openLibrary();
}

ConsoleShelfView::~ConsoleShelfView() {
    *alive = false;
    // They go on, behind what the screen the user went to asks for.
    DownloadService& service = DownloadService::instance();
    for (const std::string& id : visibleCovers)
        service.setPriority(id, emu::DlPriority::Background);
    service.unsubscribe(coverToken);
}

void ConsoleShelfView::willAppear(bool resetState) {
    Box::willAppear(resetState);
    ambient.attach(this);
}

void ConsoleShelfView::willDisappear(bool resetState) {
    Box::willDisappear(resetState);
    ambient.detach();
    saveIndex();
}

// A list on screen stays usable while it is refreshed.
void ConsoleShelfView::showLoading() {
    listPanel->setScanning(true);
    if (library->getVisibility() == Visibility::VISIBLE)
        return;
    if (empty->getVisibility() == Visibility::VISIBLE) {
        Application::giveFocus(this);
        empty->setVisibility(Visibility::GONE);
    }
    loading->setVisibility(Visibility::VISIBLE);
}

void ConsoleShelfView::openLibrary() {
    scanning = true;
    showLoading();

    const emu::Console* console = &consoleRef;
    const emu::ConsolePaths where = paths;
    std::shared_ptr<bool> token = alive;
    emu::PreparedOrder request = listPanel->orderRequest();
    brls::async([this, token, console, where, request] {
        namespace liblog = emu::liblog;
        const int64_t began = liblog::nowUs();
        std::shared_ptr<const emu::GameDb> gameDb = loadGameDb(*console);
        const int64_t dbDone = liblog::nowUs();
        auto scan = std::make_shared<Scan>();
        const bool usable = emu::loadLibraryIndex(where, DownloadService::instance().coverVersion(), scan->games);
        const int64_t indexDone = liblog::nowUs();
        // Covers that finished while the list was closed are on the card already.
        const size_t coversFound =
            usable ? emu::markCoversOnCard(scan->games,
                                           [&where](const Game& game) {
                                               return fileExists(emu::coverPath(where, game.rom.title));
                                           })
                   : 0;
        if (usable) {
            scan->items.reserve(scan->games.size());
            for (const Game& game : scan->games)
                scan->items.push_back(makeItem(gameDb.get(), game));
            scan->order = request;
            scan->order.shown = emu::libraryOrder(scan->items, request.query, request.sort);
        }
        liblog::note("index: {} games in {} ms | db {} read {} names+order {}, usable {}",
                     scan->games.size(), (liblog::nowUs() - began) / 1000,
                     (dbDone - began) / 1000, (indexDone - dbDone) / 1000,
                     (liblog::nowUs() - indexDone) / 1000, usable);
        liblog::flushSoon();
        if (coversFound > 0)
            liblog::note("index: {} covers found on the card", coversFound);
        brls::sync([this, token, scan, gameDb, usable, coversFound] {
            if (!*token)
                return;
            scanning = false;
            if (!usable) {
                rescan(emu::RescanFrom::Refresh);
                return;
            }
            if (!db) {
                db = gameDb;
                createDataQueue();
            }
            showGames(*scan);
            if (coversFound > 0) {
                indexDirty = true;
                saveIndex();
            }
            checkFolder();
        });
    });
}

void ConsoleShelfView::checkFolder() {
    std::vector<std::string> known;
    known.reserve(games.size());
    for (const Game& game : games)
        known.push_back(game.rom.fileName);

    const emu::Console* console = &consoleRef;
    const emu::ConsolePaths where = paths;
    std::shared_ptr<bool> token = alive;
    const uint64_t forGeneration = generation;
    brls::async([this, token, console, where, known, forGeneration] {
        namespace liblog = emu::liblog;
        const int64_t began = liblog::nowUs();
        std::vector<std::string> names;
        if (!emu::listRomNames(where.roms, *console, names)) {
            // A card that cannot be read says nothing about the games on it.
            liblog::note("folder check: could not read {}", where.roms);
            liblog::flushSoon();
            return;
        }
        emu::LibraryDiff diff = emu::diffLibrary(known, names);
        auto change = std::make_shared<FolderChange>();
        change->removed = std::move(diff.removed);
        for (const std::string& name : diff.added) {
            Game game;
            game.rom = emu::romEntryFor(where.roms, name);
            if (!emu::romFileUsable(game.rom.path))
                continue;
            readCoverState(where, game);
            readGameData(where, game);
            change->added.push_back(std::move(game));
        }
        liblog::note("folder check: {} names in {} ms, {} new, {} gone", names.size(),
                     (liblog::nowUs() - began) / 1000, change->added.size(),
                     change->removed.size());
        liblog::flushSoon();
        if (change->added.empty() && change->removed.empty())
            return;
        brls::sync([this, token, change, forGeneration] {
            if (*token)
                applyFolderChange(*change, forGeneration);
        });
    });
}

void ConsoleShelfView::applyFolderChange(const FolderChange& change, uint64_t forGeneration) {
    // Renumbering now would break what is running. The index stays as it was,
    // so the next opening finds the same difference.
    if (forGeneration != generation || scanning || launching ||
        (dataQueue && dataQueue->running())) {
        emu::liblog::note("folder check: change left for the next opening");
        return;
    }
    if (current)
        restoreRom = games[*current].rom.fileName;

    std::vector<std::string> removed = change.removed;
    std::sort(removed.begin(), removed.end());
    Scan scan;
    scan.games.reserve(games.size() + change.added.size());
    for (const Game& game : games)
        if (!std::binary_search(removed.begin(), removed.end(), game.rom.fileName))
            scan.games.push_back(game);
    scan.games.insert(scan.games.end(), change.added.begin(), change.added.end());
    std::stable_sort(scan.games.begin(), scan.games.end(), [](const Game& a, const Game& b) {
        return emu::romFileNameLess(a.rom.fileName, b.rom.fileName);
    });
    scan.items.reserve(scan.games.size());
    for (const Game& game : scan.games)
        scan.items.push_back(itemFor(game));
    scan.order = listPanel->orderRequest();
    scan.order.shown = emu::libraryOrder(scan.items, scan.order.query, scan.order.sort);

    showGames(scan);
    indexDirty = true;
    saveIndex();
}

void ConsoleShelfView::saveIndex(bool wait) {
    if (!indexDirty || scanning)
        return;
    if (wait) {
        indexDirty = false;
        emu::saveLibraryIndex(paths, DownloadService::instance().coverVersion(), games);
        emu::writeRomCount(paths, static_cast<int>(games.size()));
        return;
    }
    if (indexSaving)
        return; // saved again when the one running ends
    indexDirty = false;
    indexSaving = true;
    auto snapshot = std::make_shared<std::vector<Game>>(games);
    const emu::ConsolePaths where = paths;
    std::shared_ptr<bool> token = alive;
    brls::async([this, token, snapshot, where] {
        if (!emu::saveLibraryIndex(where, DownloadService::instance().coverVersion(), *snapshot))
            emu::liblog::bug("library index could not be saved");
        emu::writeRomCount(where, static_cast<int>(snapshot->size()));
        brls::sync([this, token] {
            if (!*token)
                return;
            indexSaving = false;
            saveIndex();
        });
    });
}

void ConsoleShelfView::rescan(emu::RescanFrom from) {
    const bool clearMisses = emu::clearsCoverMisses(from);
    // A rescan picked on screen asks for the covers again, even ones cancelled in Downloads.
    if (emu::releasesCoverHolds(from))
        DownloadService::instance().releaseCovers(consoleRef.slug);
    if (scanning)
        return;
    scanning = true;
    // The downloads go on: the queue follows the games by file name, and
    // showGames hands it the new numbering.
    failure.reset();
    listPanel->setBatchStopped(std::nullopt);
    showLoading();

    if (current)
        restoreRom = games[*current].rom.fileName;

    const emu::Console* console = &consoleRef;
    const emu::ConsolePaths where = paths;
    std::shared_ptr<bool> token = alive;
    emu::PreparedOrder request = listPanel->orderRequest();
    emu::liblog::note("rescan start: {}, clearMisses {}", console->name, clearMisses);
    brls::async([this, token, console, where, clearMisses, request] {
        namespace liblog = emu::liblog;
        const int64_t began = liblog::nowUs();
        std::shared_ptr<const emu::GameDb> gameDb = loadGameDb(*console);
        const int64_t dbDone = liblog::nowUs();
        emu::ensureFolders(where);
        if (clearMisses)
            emu::clearCoverMisses(where);
        const int64_t foldersDone = liblog::nowUs();
        // Shared, not captured: closures passed to brls::sync get copied.
        auto scan = std::make_shared<Scan>();
        std::vector<Game>& found = scan->games;
        std::vector<emu::RomEntry> roms = emu::scanRoms(where.roms, *console);
        emu::writeRomCount(where, static_cast<int>(roms.size()));
        const int64_t listDone = liblog::nowUs();
        int64_t coverUs = 0, dataUs = 0, worstUs = 0;
        std::string worstRom;
        found.reserve(roms.size());
        for (emu::RomEntry& rom : roms) {
            Game game;
            const int64_t gameStart = liblog::nowUs();
            game.rom = std::move(rom);
            readCoverState(where, game);
            const int64_t coverDone = liblog::nowUs();
            readGameData(where, game);
            const int64_t gameDone = liblog::nowUs();
            coverUs += coverDone - gameStart;
            dataUs += gameDone - coverDone;
            if (gameDone - gameStart > worstUs) {
                worstUs = gameDone - gameStart;
                worstRom = game.rom.title;
            }
            found.push_back(std::move(game));
        }
        const int64_t readDone = liblog::nowUs();
        scan->items.reserve(found.size());
        for (const Game& game : found)
            scan->items.push_back(makeItem(gameDb.get(), game));
        const int64_t namesDone = liblog::nowUs();
        scan->order = request;
        scan->order.shown = emu::libraryOrder(scan->items, request.query, request.sort);
        const int64_t finished = liblog::nowUs();
        liblog::note("scan: {} games in {} ms | db {} folders {} list {} covers {} data {} "
                     "(worst {} ms: {}) names {} order {}",
                     found.size(), (finished - began) / 1000, (dbDone - began) / 1000,
                     (foldersDone - dbDone) / 1000, (listDone - foldersDone) / 1000,
                     coverUs / 1000, dataUs / 1000, worstUs / 1000, worstRom,
                     (namesDone - readDone) / 1000, (finished - namesDone) / 1000);
        if (scan->items.size() != found.size())
            liblog::bug("scan made {} items for {} games", scan->items.size(), found.size());
        for (size_t index : scan->order.shown)
            if (index >= found.size()) {
                liblog::bug("scan order points at game {} of {}", index, found.size());
                break;
            }
        if (!emu::saveLibraryIndex(where, DownloadService::instance().coverVersion(), found))
            liblog::bug("library index could not be saved");
        liblog::flushSoon();
        brls::sync([this, token, scan, gameDb, finished] {
            if (!*token)
                return;
            const int64_t arrived = emu::liblog::nowUs();
            scanning = false;
            if (!db) {
                db = gameDb;
                createDataQueue();
            }
            showGames(*scan);
            emu::liblog::note("show: waited {} ms for the UI thread, showGames {} ms",
                              (arrived - finished) / 1000,
                              (emu::liblog::nowUs() - arrived) / 1000);
            emu::liblog::flushSoon();
        });
    });
}

void ConsoleShelfView::createDataQueue() {
    dataQueue = std::make_unique<GameDataQueue>(consoleRef);
    dataQueue->onStep = [this](size_t index, emu::DataStep step) {
        if (dataQueue->current() == index)
            dataStep = step;
        applyStep(index);
    };
    dataQueue->onFinished = [this](size_t index, const emu::DataOutcome& outcome) {
        dataFinished(index, outcome);
    };
    dataQueue->onStopped = [this](emu::DataStop stop) { dataStopped(stop); };
    dataQueue->onAdvanced = [this] { applyProgress(); };
}

void ConsoleShelfView::showGames(Scan& scan) {
    generation++;
    coverRows.clear();
    visibleCovers.clear();
    // Its index is in the old numbering.
    shownIndex.reset();
    loading->setVisibility(Visibility::GONE);
    listPanel->setScanning(false);
    if (announceScan) {
        announceScan = false;
        Application::notify(emuScanNotice(scan.games.size()));
    }
    // The downloads go on: the queue follows the games by file name.
    dataStep.reset();
    failure.reset();
    stoppedIndex.reset();
    retry.reset();
    listPanel->setBatchStopped(std::nullopt);

    View* focus = Application::getCurrentFocus();
    const bool focusHere = !focus || isInside(focus, this);

    games = std::move(scan.games);
    const bool none = games.empty();
    std::vector<std::string> fileNames;
    fileNames.reserve(games.size());
    for (const Game& game : games)
        fileNames.push_back(game.rom.fileName);
    dataQueue->setGames(std::move(fileNames));
    batchActive = dataQueue->running();

    // The panel reports its first result as current while it fills, then
    // focusGame picks the game to restore: the details wait for that one.
    rebuilding = true;
    listPanel->setItems(std::move(scan.items), std::move(scan.order));

    library->setVisibility(none ? Visibility::GONE : Visibility::VISIBLE);
    empty->setVisibility(none ? Visibility::VISIBLE : Visibility::GONE);
    setActionAvailable(BUTTON_LT, !none);
    if (none) {
        rebuilding = false;
        onCurrent(std::nullopt);
        if (focusHere)
            Application::giveFocus(empty);
        applyProgress();
        return;
    }

    size_t index = 0;
    for (size_t i = 0; i < games.size(); i++)
        if (games[i].rom.fileName == restoreRom)
            index = i;
    if (focusHere)
        listPanel->focusGame(index);
    rebuilding = false;
    if (current)
        showDetails();
    else
        detailsPanel->setVisibility(Visibility::INVISIBLE);
    applyProgress();

    // A launch waiting for the downloads to stop asks again if it gives up.
    if (!launching)
        fetchCovers(current.value_or(index));
}

const emu::GameInfo* ConsoleShelfView::infoFor(const Game& game) const {
    return infoIn(db.get(), game);
}

emu::LibraryItem ConsoleShelfView::itemFor(const Game& game) const {
    return makeItem(db.get(), game);
}

GameDetails ConsoleShelfView::detailsFor(size_t index) const {
    const Game& game = games[index];
    GameDetails details;
    details.name = itemFor(game).name;
    details.fileName = game.rom.fileName;
    details.hasData = game.hasData;
    // Before the download nothing says the game is unknown.
    details.identified = !game.hasData || game.meta.identified;
    if (const emu::GameInfo* info = infoFor(game))
        details.facts = *info;
    if (game.hasData) {
        emu::GameInfo& facts = details.facts;
        const emu::GameMeta& meta = game.meta;
        if (facts.genre.empty())
            facts.genre = meta.genre;
        if (facts.developer.empty())
            facts.developer = meta.developer;
        if (facts.publisher.empty())
            facts.publisher = meta.publisher;
        if (facts.players <= 0)
            facts.players = meta.players;
        if (facts.year <= 0)
            facts.year = meta.year;
    }
    if (game.hasData && game.meta.identified)
        details.regions = emu::noIntroRegions(game.meta.canonical);
    details.snapPath = game.snapPath;
    details.titlePath = game.titlePath;
    details.snap = game.meta.snap;
    details.title = game.meta.title;
    details.synopsis = game.meta.synopsisText;
    return details;
}

void ConsoleShelfView::bindRow(GameRowCell& cell, size_t index) {
    if (index >= games.size())
        return;
    const Game& game = games[index];
    // Played once the press is handled: launching closes the app.
    const uint64_t forGeneration = generation;
    cell.onPlay = [this, index, forGeneration] {
        if (current != index)
            return;
        if (Application::getInputType() == InputType::TOUCH &&
            getCPUTimeUsec() - currentAt < kTapPlayUsec)
            return;
        std::shared_ptr<bool> token = alive;
        brls::sync([this, token, index, forGeneration] {
            if (*token && forGeneration == generation)
                play(index);
        });
    };

    if (game.hasCover)
        cell.setCover(emu::coverPath(paths, game.rom.title));
    else
        cell.clearCover();

    const std::optional<size_t> downloading =
        dataQueue ? dataQueue->current() : std::nullopt;
    const bool stepping = downloading == index && dataStep.has_value();
    std::optional<int> percent;
    if (stepping)
        percent = (int)std::lround(emu::stepProgress(*dataStep) * 100);
    // Waiting, or picked by the queue but not at its first step yet.
    cell.setDataState(game.hasData, percent,
                      dataQueue && dataQueue->queued(index) && !stepping);

    const emu::LibraryItem item = itemFor(game);
    std::string sub;
    if (!game.hasData) {
        sub = "emu/no_data"_i18n;
    } else {
        if (item.year > 0)
            sub = std::to_string(item.year);
        if (!item.genre.empty())
            sub += (sub.empty() ? "" : " · ") + item.genre;
    }
    cell.setGame(item.name, sub, item.year > 0 ? std::to_string(item.year) : "");
}

void ConsoleShelfView::onCurrent(std::optional<size_t> index) {
    if (index && *index >= games.size())
        index.reset();
    const Time now = getCPUTimeUsec();
    const bool burst = now - currentAt < kDetailsBurstUs;
    current = index;
    currentAt = now;
    const unsigned ticket = ++detailsTicket;
    if (rebuilding) {
        // showGames shows the details once the list has settled.
    } else if (!current) {
        // Nothing matches the search: no game to show.
        shownIndex.reset();
        detailsPanel->setVisibility(Visibility::INVISIBLE);
    } else if (!burst || !shownIndex) {
        showDetails();
    } else {
        std::shared_ptr<bool> token = alive;
        brls::delay(kDetailsSettleMs, [this, token, ticket] {
            if (*token && ticket == detailsTicket)
                showDetails();
        });
    }
    // The rows draw the current game themselves; only the details and the
    // hints depend on it here.
    holdAmbient();
    applyActions();
    scheduleCoverPriorities();
    keepFocus();
}

void ConsoleShelfView::showDetails() {
    // Back on the game already shown (A, B, A quickly): nothing changed.
    if (!current || shownIndex == current)
        return;
    // setVisibility runs willAppear even when nothing changes.
    if (detailsPanel->getVisibility() != Visibility::VISIBLE)
        detailsPanel->setVisibility(Visibility::VISIBLE);
    detailsPanel->show(detailsFor(*current), true);
    shownIndex = current;
    applyDetailsProgress();
}

void ConsoleShelfView::applyDetailsProgress() {
    if (!current || shownIndex != current)
        return;
    const size_t i = *current;
    const bool downloading = dataQueue && dataQueue->current() == i;
    const std::optional<emu::DataStep> step =
        downloading ? dataStep : std::optional<emu::DataStep>();
    detailsPanel->setFailed(failure && failure->index == i
                                ? std::optional<emu::DataStop>(failure->stop)
                                : std::nullopt);
    // Waiting, or picked by the queue but not at its first step yet.
    detailsPanel->setProgress(step, dataQueue && dataQueue->queued(i) && !step);
}

void ConsoleShelfView::holdAmbient() {
    ambient.clear(kAmbientOutMs);
    ambientHeld = true;
    const unsigned ticket = ++ambientTicket;
    std::shared_ptr<bool> token = alive;
    brls::delay(kAmbientSettleMs, [this, token, ticket] {
        if (!*token || ticket != ambientTicket)
            return;
        ambientHeld = false;
        applyAmbient();
    });
}

// The gameplay capture when there is one, else the cover.
void ConsoleShelfView::applyAmbient() {
    if (ambientHeld)
        return;
    if (!current) {
        ambient.clear();
        return;
    }
    const Game& game = games[*current];
    if (!game.snapPath.empty())
        ambient.select(game.snapPath);
    else if (game.hasCover)
        ambient.select(emu::coverPath(paths, game.rom.title));
    else
        ambient.clear();
}

void ConsoleShelfView::openMore() {
    std::vector<OptionsSheet::Item> items;
    if (current) {
        items.push_back({games[*current].hasData ? "library/details/update"_i18n
                                                 : "library/hint/download"_i18n,
                         [this] {
                             if (current)
                                 download(*current);
                         }});
    }
    items.push_back({"library/list/hint_search"_i18n, [this] { listPanel->openSearch(); }});
    items.push_back({"library/list/hint_sort"_i18n, [this] { listPanel->openSort(); }});
    items.push_back({"library/list/hint_mode"_i18n, [this] { listPanel->toggleMode(); }});
    if (listPanel->batchActionAvailable())
        items.push_back({listPanel->batchActionLabel(),
                         [this] { listPanel->downloadAllOrCancel(); }});
    items.push_back({"emu/rescan"_i18n, [this] {
                         announceScan = true;
                         rescan(emu::RescanFrom::Menu);
                     }});
    OptionsSheet::open("emu/more_options"_i18n, std::move(items));
}

void ConsoleShelfView::applyActions() {
    const bool any = current.has_value();
    setActionAvailable(BUTTON_X, !games.empty());
    setActionAvailable(BUTTON_Y, any);
    if (any) {
        const Game& game = games[*current];
        const bool favorite = Settings::instance().is_local_favorite(
            consoleRef.slug, game.rom.fileName);
        updateActionHint(BUTTON_Y,
                         favorite ? "app_list/unstar"_i18n : "app_list/star"_i18n);
    }
    Application::getGlobalHintsUpdateEvent()->fire();
}

void ConsoleShelfView::applyProgress() {
    listPanel->refreshRows();
    applyDetailsProgress();
    applyBatchProgress();
    keepFocus();
}

// A step of the game downloading: only its row, the details and the batch
// line change.
void ConsoleShelfView::applyStep(size_t index) {
    listPanel->refreshRow(index);
    applyDetailsProgress();
    applyBatchProgress();
    keepFocus();
}

void ConsoleShelfView::applyBatchProgress() {
    const std::optional<size_t> downloading =
        dataQueue ? dataQueue->current() : std::nullopt;
    size_t missing = 0;
    for (const Game& game : games)
        if (needsData(game))
            missing++;

    const bool running = dataQueue && dataQueue->running();
    listPanel->holdOrder(running);
    const size_t total = running ? dataQueue->total() : 0;
    const size_t done = running ? dataQueue->done() : 0;
    int percent = 0;
    if (total > 0) {
        const float step = dataStep ? emu::stepProgress(*dataStep) : 0.0f;
        percent = (int)std::lround((done + step) * 100 / total);
    }
    std::string name;
    if (downloading && *downloading < games.size())
        name = itemFor(games[*downloading]).name;
    listPanel->setBatch(running, done, total, percent, name, missing);
}

void ConsoleShelfView::keepFocus() {
    View* focus = Application::getCurrentFocus();
    if (!current || !focus || !isInside(focus, detailsPanel))
        return;
    for (View* v = focus; v && v != detailsPanel; v = v->getParent()) {
        if (v->getVisibility() != Visibility::VISIBLE) {
            listPanel->focusGame(*current);
            return;
        }
    }
}

void ConsoleShelfView::download(size_t index) {
    // The scan may number the games differently.
    if (!dataQueue || scanning || index >= games.size())
        return;
    failure.reset();
    dataQueue->enqueue(index, games[index].rom);
    applyProgress();
}

void ConsoleShelfView::downloadAll() {
    if (!dataQueue || scanning)
        return;
    failure.reset();
    retry.reset();
    listPanel->setBatchStopped(std::nullopt);
    batchActive = true;
    // The picked game first, then the others.
    if (current && needsData(games[*current]))
        dataQueue->enqueue(*current, games[*current].rom, emu::DlPriority::Batch);
    for (size_t i = 0; i < games.size(); i++)
        if (needsData(games[i]))
            dataQueue->enqueue(i, games[i].rom, emu::DlPriority::Batch);
    if (!dataQueue->running())
        batchActive = false;
    applyProgress();
}

void ConsoleShelfView::retryStopped() {
    if (!dataQueue || scanning || !retry)
        return;
    const Retry again = *retry;
    retry.reset();
    failure.reset();
    listPanel->setBatchStopped(std::nullopt);
    // A refresh stops on a game that already has data: it goes first too.
    if (again.index < games.size())
        dataQueue->enqueue(again.index, games[again.index].rom);
    if (again.batch) {
        batchActive = true;
        for (size_t i = 0; i < games.size(); i++)
            if (needsData(games[i]))
                dataQueue->enqueue(i, games[i].rom, emu::DlPriority::Batch);
    }
    if (!dataQueue->running())
        batchActive = false;
    applyProgress();
}

void ConsoleShelfView::cancelData() {
    if (dataQueue)
        dataQueue->cancel();
    dataStep.reset();
    batchActive = false;
    applyProgress();
}

void ConsoleShelfView::dataFinished(size_t index, const emu::DataOutcome& outcome) {
    dataStep.reset();
    if (outcome.stop != emu::DataStop::None) {
        stoppedIndex = index;
        stoppedInBatch = batchActive;
    }
    // The queue is already empty here when this was the last game or it stopped.
    if (!dataQueue->running())
        batchActive = false;
    // What the download wrote is read off the UI thread: a few files and a
    // stat each, for every game of a batch.
    if (index < games.size()) {
        auto game = std::make_shared<Game>(games[index]);
        const emu::ConsolePaths where = paths;
        const uint64_t forGeneration = generation;
        std::shared_ptr<bool> token = alive;
        brls::async([this, token, game, where, index, forGeneration] {
            readGameData(where, *game);
            // ScreenScraper may have brought the cover along.
            game->hasCover = fileExists(emu::coverPath(where, game->rom.title));
            brls::sync([this, token, game, index, forGeneration] {
                if (*token && forGeneration == generation && index < games.size())
                    dataRead(index, *game);
            });
        });
    }
    applyProgress();
}

void ConsoleShelfView::dataRead(size_t index, const Game& read) {
    // Only what readGameData sets: the covers may have changed meanwhile.
    Game& game = games[index];
    game.snapPath = read.snapPath;
    game.titlePath = read.titlePath;
    game.hasData = read.hasData;
    game.meta = read.meta;
    indexDirty = true;
    listPanel->setItem(index, itemFor(game));
    // A details change still waiting will read the new data itself.
    if (current == index && shownIndex == index) {
        detailsPanel->show(detailsFor(index), false);
        applyAmbient();
        applyActions();
    }
    if (read.hasCover)
        coverArrived(index);
    retryCover(index);
    if (!dataQueue || !dataQueue->running())
        saveIndex();
    applyBatchProgress(); // the count of games without data
}

void ConsoleShelfView::dataStopped(emu::DataStop stop) {
    if (stop != emu::DataStop::Cancelled && stoppedIndex) {
        failure = Failure{*stoppedIndex, stop};
        retry = Retry{*stoppedIndex, stoppedInBatch};
        listPanel->setBatchStopped(stop);
    }
    stoppedIndex.reset();
    applyProgress();
}

void ConsoleShelfView::play(size_t index) {
    // A scan in progress is about to renumber the games.
    if (launching || scanning || index >= games.size())
        return;
    launching = true;
    // Nothing may be downloading or writing to the SD card while the app
    // hands over.
    auto stopped = std::make_shared<bool>(false);
    DownloadService::instance().suspend([stopped] { *stopped = true; });
    waitForCovers({index, games[index].rom, generation, stopped}, 0);
}

void ConsoleShelfView::waitForCovers(const LaunchTarget& target, int attempt) {
    if (target.generation != generation) {
        endLaunch(false);
        return;
    }
    if (*target.stopped) {
        if (stopLoader) {
            Dialog* loader = stopLoader;
            stopLoader = nullptr;
            std::shared_ptr<bool> token = alive;
            loader->close([this, token, target] {
                if (!*token) {
                    DownloadService::instance().resumeAll();
                    return;
                }
                launch(target);
            });
        } else {
            launch(target);
        }
        return;
    }

    if (attempt >= kStopPolls) {
        brls::Logger::warning("ConsoleShelf: downloads did not stop");
        endLaunch(true);
        return;
    }

    // From the second look: stopping usually takes less than one poll.
    if (attempt == 1) {
        stopLoader = createLoadingDialog("emu/opening"_i18n);
        stopLoader->open();
    }
    std::shared_ptr<bool> token = alive;
    brls::delay(kStopPollMs, [this, token, target, attempt] {
        if (*token)
            waitForCovers(target, attempt + 1);
        else
            DownloadService::instance().resumeAll();
    });
}

void ConsoleShelfView::launch(const LaunchTarget& target) {
    // The list was rebuilt while waiting: the game may not be where it was.
    if (target.generation != generation) {
        endLaunch(false);
        return;
    }
    saveIndex(true);
    if (emu::launchRom(consoleRef, target.rom, emu::Origin::Shelf, -1))
        return; // quitting: the saved queue resumes on the next start
    DownloadService::instance().resumeAll();
    launching = false;

    // The game may have been deleted since the shelf was filled.
    if (!fileExists(target.rom.path))
        rescan(emu::RescanFrom::Refresh);
    else
        fetchCovers(target.index);
}

void ConsoleShelfView::endLaunch(bool notify) {
    DownloadService::instance().resumeAll();
    launching = false;
    Dialog* loader = stopLoader;
    stopLoader = nullptr;
    std::shared_ptr<bool> token = alive;
    auto resume = [this, token, notify] {
        if (!*token)
            return;
        if (notify)
            Application::notify("emu/try_again"_i18n);
        fetchCovers(current.value_or(0));
    };
    if (loader)
        loader->close(resume);
    else
        resume();
}

void ConsoleShelfView::fetchCovers(size_t first) {
    coverRows.clear();
    visibleCovers.clear();

    const std::vector<size_t> around = listPanel->itemsAround(first, kVisibleCoverRows);
    const std::set<size_t> near(around.begin(), around.end());
    std::vector<emu::DlTask> tasks;
    for (size_t i = 0; i < games.size(); i++) {
        const Game& game = games[i];
        if (game.hasCover || game.missed)
            continue;
        // Two files of one game share a cover, and so a task.
        std::vector<size_t>& rows = coverRows[emu::coverId(consoleRef.slug, game.rom.title)];
        rows.push_back(i);
        if (rows.size() > 1)
            continue;
        const bool visible = near.count(i) > 0;
        tasks.push_back(emu::coverTask(consoleRef, game.rom.title,
                                       game.hasData ? game.meta.canonical : std::string(),
                                       visible ? emu::DlPriority::Visible
                                               : emu::DlPriority::Background));
        if (visible)
            visibleCovers.insert(tasks.back().id);
    }
    DownloadService::instance().submitAll(std::move(tasks));
}

void ConsoleShelfView::retryCover(size_t index) {
    const Game& game = games[index];
    if (launching || game.hasCover || !game.hasData || game.meta.canonical.empty())
        return;
    // Only worth it when the data brought a name that was not tried yet.
    if (emu::thumbNameCandidates(game.meta.canonical, game.rom.title).size() <=
        emu::coverNameCandidates(game.rom.title).size())
        return;

    emu::clearCoverMiss(paths, game.rom.title);
    games[index].missed = false;
    indexDirty = true;

    const std::string id = emu::coverId(consoleRef.slug, game.rom.title);
    std::vector<size_t> around;
    if (current)
        around = listPanel->itemsAround(*current, kVisibleCoverRows);
    const bool visible = std::find(around.begin(), around.end(), index) != around.end();
    // A run already under way has the old name: it is dropped and goes again.
    DownloadService& service = DownloadService::instance();
    service.cancel(id);
    service.submit(emu::coverTask(consoleRef, game.rom.title, game.meta.canonical,
                                  visible ? emu::DlPriority::Visible
                                          : emu::DlPriority::Background));
    std::vector<size_t>& rows = coverRows[id];
    if (std::find(rows.begin(), rows.end(), index) == rows.end())
        rows.push_back(index);
    if (visible)
        visibleCovers.insert(id);
}

// Scrolling moves the focus many times a second: only the last place counts.
void ConsoleShelfView::scheduleCoverPriorities() {
    if (coverPrioritiesDue)
        return;
    coverPrioritiesDue = true;
    std::shared_ptr<bool> token = alive;
    brls::delay(kCoverPriorityMs, [this, token] {
        if (!*token)
            return;
        coverPrioritiesDue = false;
        applyCoverPriorities();
    });
}

void ConsoleShelfView::applyCoverPriorities() {
    if (!current)
        return;
    std::set<std::string> visible;
    for (size_t i : listPanel->itemsAround(*current, kVisibleCoverRows)) {
        if (i >= games.size())
            continue;
        std::string id = emu::coverId(consoleRef.slug, games[i].rom.title);
        if (coverRows.count(id))
            visible.insert(std::move(id));
    }

    DownloadService& service = DownloadService::instance();
    for (const std::string& id : visibleCovers)
        if (!visible.count(id))
            service.setPriority(id, emu::DlPriority::Background);
    for (const std::string& id : visible)
        if (!visibleCovers.count(id))
            service.setPriority(id, emu::DlPriority::Visible);
    visibleCovers = std::move(visible);
}

// Every task of the service comes through here: anything but a cover of this
// list that has just ended leaves early.
void ConsoleShelfView::coverEvent(const DlEvent& event) {
    // The queue is paused whole: a batch that was running will not go on.
    // The app-wide listener (watchDiskStops) says so, once per stop.
    // Covers come with their id or, paused many at once, with none; dataFinished
    // handles the game data's own stop.
    if (event.result == emu::DlResult::Disk &&
        (event.id.empty() || event.id.rfind("cover:", 0) == 0)) {
        batchActive = false;
        return;
    }
    if (event.state != emu::DlState::Done ||
        (event.result != emu::DlResult::Done && event.result != emu::DlResult::Gone))
        return;
    auto found = coverRows.find(event.id);
    if (found == coverRows.end())
        return;
    const std::vector<size_t> rows = std::move(found->second);
    coverRows.erase(found);
    visibleCovers.erase(event.id);
    for (size_t index : rows) {
        if (event.result == emu::DlResult::Done)
            coverArrived(index);
        else
            coverMissedOn(index);
    }
    if (coverRows.empty())
        saveIndex();
}

void ConsoleShelfView::coverArrived(size_t index) {
    if (index >= games.size() || games[index].hasCover)
        return;
    games[index].hasCover = true;
    indexDirty = true;
    listPanel->refreshRow(index);
    if (current == index)
        applyAmbient();
}

void ConsoleShelfView::coverMissedOn(size_t index) {
    if (index >= games.size())
        return;
    games[index].missed = true;
    indexDirty = true;
}

void ConsoleShelfView::draw(NVGcontext* vg, float x, float y, float width,
                            float height, Style style, FrameContext* ctx) {
    // Without a BackdropFrame the glow stays inside the content area.
    ambient.drawFallback(vg, x, y, width, height);
    Box::draw(vg, x, y, width, height, style, ctx);
}

#endif // EQX_EMU_UI
