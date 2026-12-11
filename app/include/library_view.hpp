//
//  library_view.hpp
//  Equinox
//
//  The library room: the user's own catalog (a URL they typed, or a file they
//  put on the card), as a list with details or as a grid of covers, a page at
//  a time. A game goes from here to the torrent queue through its magnet link.
//  The room opens from the copy of the catalog kept on the card: the network
//  is asked only the first time and when the user says "update".
//

#pragma once

#include "LibraryBadge.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryFetch.hpp"
#include "LibraryFiles.hpp"
#include "LibraryImages.hpp"
#include "LibraryQuery.hpp"
#include "LibrarySources.hpp"
#include "library_grid.hpp"
#include "library_shots.hpp"
#include "room_menu.hpp"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// The details of one game over the grid: a panel that comes in from the
// right, with the room's own details drawn in it. B or a touch outside
// closes it; L and R go to the game before and after; the left stick,
// pressed, shows its screenshots full screen.
class LibrarySheet : public brls::Box {
  public:
    struct Content {
        std::string key;     // another key: another game, shown from its top
        std::string title;
        std::string state;   // "Downloading 43%", or empty
        RoomInfo info;
        std::string action;  // what A does, or empty for nothing
        bool shots = false;  // it has screenshots to see
    };

    // content: asked again a few times a second, so what it shows follows
    // the download. act: A. step: the game before (-1) or after (1). shots:
    // its screenshots, full screen.
    static void open(std::function<Content()> content, std::function<void()> act, std::function<void(int)> step,
                     std::function<void()> shots);
    // Closes the one that is open, then runs `then`.
    static void close(std::function<void()> then = nullptr);
    // One is open and not leaving.
    static bool isOpen();

    ~LibrarySheet() override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    bool isTranslucent() override { return true; }
    brls::View* getDefaultFocus() override { return this; }

  private:
    LibrarySheet(std::function<Content()> content, std::function<void()> act, std::function<void(int)> step,
                 std::function<void()> shots);

    std::function<Content()> content;
    Content shown;
    RoomDetails* details = nullptr;
    brls::Time openedAt = 0, readAt = 0;

    void read();
};

class LibraryView : public brls::Box {
  public:
    LibraryView();
    ~LibraryView() override;

    // Back in the room: the card, the console and the disks may have changed.
    void lookAgain();

    // The address of the catalog (`catalog`) or of its statistics was saved
    // elsewhere (the browser page): an open library reads again, as when it
    // is typed here. UI thread.
    static void urlChanged(bool catalog);
    // "Hide games with up to N sources" was saved elsewhere (the browser
    // page): an open library lists again, as when it is chosen here. UI thread.
    static void hideFewChanged(int hideFew);
    // The file sources were saved elsewhere (the browser page): an open library
    // reads them again, as when they are changed here. UI thread.
    static void fileSourcesChanged();

    brls::View* getDefaultFocus() override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    using Clock = std::chrono::steady_clock;
    enum class Image { Asked, Here, Failed };
    struct Asked {
        Image state = Image::Asked;
        std::string path;  // where it is kept
        std::shared_ptr<std::atomic<bool>> stop;  // still waiting, and no longer wanted
        // The ImagePriority asked last: what it goes to the network at, once the card had not got it.
        // -1: no longer wanted while the card was looked at; it does not go to the network.
        std::shared_ptr<std::atomic<int>> priority;
    };

    RoomMenu* menu = nullptr;
    LibraryGrid* grid = nullptr;
    bool gridShown = false;
    // A cover came to the list: its rows are asked again once, in the next frame.
    bool menuStale = false;
    float pageLeft = 0, pageWidth = 0; // "ZL ‹ Page 2 of 9 › ZR" as drawn: a touch turns the page
    // The top and bottom lines as drawn: made again when what they say changed, and once a second for the age.
    std::string topDrawn, updateDrawn, footDrawn;
    bool linesStale = true;
    Clock::time_point linesAt{};

    library::Store store;
    library::Loaded loaded;
    library::Prefs prefs;
    std::string search;  // not kept between runs
    library::Arranged arranged;
    library::Marker marker;
    std::vector<library::Act> acts;  // what A does on each entry, as the rows say it
    size_t page = 0;       // of the arranged games; fill() settles it
    library::Page shown;   // the page on the screen
    bool loading = false, updating = false;  // updating: the user asked for the catalog again
    unsigned loadTicket = 0, consoleTicket = 0;
    std::shared_ptr<std::atomic<bool>> stopLoad;  // of the catalog being read: a newer one, or leaving, stops it

    // What the console and the queue say, read off the UI thread or from the
    // services' snapshots.
    std::set<uint64_t> installed;
    // Of the console, with installed: the version of each game's update and of its DLC.
    library::InstalledVersions installedVersions;
    library::Space space;
    bool spaceKnown = false;
    std::vector<TorrentStatus> torrents;
    std::vector<InstallStatus> installs;
    std::map<std::string, size_t> queued;  // torrent id: index into torrents
    int torrentToken = 0, installToken = 0;
    bool stale = true, consoleStale = false;
    bool consoleRead = false;  // new games or free space: every entry is marked again
    Clock::time_point lastRead{}, lastConsole{};

    std::string selectedId;
    mutable std::string detailsId;  // whose details are these
    mutable library::Details details;
    std::unordered_map<std::string, size_t> byId;   // into the catalog's entries
    std::unordered_map<std::string, Asked> images;  // by URL
    std::vector<std::string> wanted;                // the covers of the page on the screen
    std::vector<std::string> ahead;                 // of the page after it, to the card only
    // The covers of a page come behind it: since when. "Loading covers 12 of 48"
    // says so in a corner a while, never over a page whose covers were here.
    bool waiting = false;
    // The empty library: its text is drawn under the two actions.
    bool emptyNote = false;
    Clock::time_point waitSince{};
    library::ImageQueue fetcher{4};  // pictures downloaded at once, the game focused first
    // Looked for on the card first, on a thread of its own: a picture kept there never waits for a
    // download. After `fetcher`: it is stopped first, as its jobs hand pictures to `fetcher`.
    library::ImageQueue cards{1, 0};
    bool aheadHeld = false;          // the next page's covers wait: a sheet is open
    std::vector<std::string> focused;  // the pictures of the game focused or open
    std::string focusedId;
    unsigned focusTicket = 0;
    std::vector<std::string> sourcesOf;  // the games whose trackers were last asked for: the page shown
    unsigned sourcesSeen = 0;            // SourceFinder::version() as drawn
    unsigned prefetchSeen = 0;           // TorrentService::prefetchVersion() as drawn
    std::map<std::string, TorrentService::PrefetchState> fileLists;  // read when it changes
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    static std::vector<LibraryView*> views;  // the ones alive, for urlChanged()
    // urlChanged() while the focus was outside the room (a sheet, the screenshots, a keyboard):
    // applied once it is back. -1 none, 0 the statistics, 1 the catalog (which brings them too).
    int urlPending = -1;
    void applyUrl(bool catalog);
    bool fewPending = false;  // hideFewChanged() so, likewise
    bool fileSourcesPending = false;  // fileSourcesChanged() so, likewise
    void applyFileSources();
    void applyFew();
    unsigned sourcesArranged = 0;  // SourceFinder::version() at the last arrange()

    // File sources (LibraryFiles.hpp): the index addresses the user keeps, and the files
    // they list by TitleID. Read on a thread of its own; fileStop ends a read that is older.
    library::files::Sources fileSources;
    library::files::Matches fileMatches;
    std::shared_ptr<std::atomic<bool>> fileStop;
    bool fileBusy = false;
    std::time_t fileReadAt = 0;  // when every index was last read from its address; 0 until then
    // Only the games a source lists, once there is one and the user has not asked for every game.
    bool onlySourced() const { return !fileSources.urls.empty() && !fileSources.showAll; }
    void readFileSources(bool fetch);
    // The update the user asks for: the file sources are read again, then the catalog.
    void refreshAll();
    bool saveFileSources();  // false, with a notice, when the old list is still the one on the card
    void listFileGames();
    // The submenus: B in one returns to onBack, the sheet it was opened from.
    void openFileSources(std::function<void()> onBack = nullptr);
    void openTorrentSources(std::function<void()> onBack = nullptr, size_t selected = 0);
    void askFileSource();
    void queueFile(const library::files::IndexFile& file);
    void openFileChoice(const std::string& title, const std::vector<const library::files::IndexFile*>& files);

    void load(bool refresh);
    // Another catalog address, or none: what was shown is not its catalog.
    void catalogChanged();
    void readConsole();
    // The queue again, and with it every badge; rows only when one changed.
    void remark(bool force);
    // spare: what is on the screen stays listed whatever number came for it
    // (not the user's doing: a badge changed); hidden at the next page or load.
    void arrange(bool spare = false);
    // reset: the user changed what is listed, so page 1 and its first game.
    // Else the selected game stays selected, on whatever page it is now.
    void fill(bool reset = false);
    size_t perPage() const;
    // The catalog index of the game at this place of the page shown.
    size_t onPage(size_t place) const { return arranged.order[shown.first + place]; }
    // back: to the last game of the page before, as the D-pad leaves the
    // first one. False at the first or last page.
    bool turnPage(int direction, bool back);
    void forgetImages();
    void showGrid(bool on);
    // A cover came or failed: only the cards and rows that show it are asked again.
    void coverArrived(const std::string& url);
    void applyActions();

    const library::Entry* entryAt(size_t index) const;
    const library::Entry* selectedEntry() const;
    const library::Details& detailsOf(const library::Entry& entry) const;
    size_t indexOf(const std::string& id) const;  // in the catalog, or npos
    const TorrentStatus* torrentOf(const library::Entry& entry) const;

    std::string pageText() const;
    std::string topLine() const;
    std::string footLine() const;
    std::string badgeText(size_t index, bool brief) const;
    // An update to install, on a game that is not being downloaded: its badge says so.
    bool updateAt(size_t index) const;
    library::Query queryOf() const;
    std::string fitText(size_t index) const;
    std::string actionHint(size_t index) const;
    RoomInfo infoOf(size_t index, bool sheet) const;
    GridCard cardOf(size_t index) const;
    LibrarySheet::Content sheetOf(size_t index) const;

    // The file of a picture once it is on the card, or empty.
    std::string imageFile(const std::string& url) const;
    void want(const std::string& url, long timeout, library::ImagePriority priority);
    // A picture asked for and not here yet, to `priority`: only up, or (`exact`) up or down; on the
    // card's queue or the network's, wherever it waits.
    void reprioritize(const std::string& url, library::ImagePriority priority, bool exact);
    // Out of both queues before it runs. False when it was not waiting.
    bool dropImage(const std::string& url);
    // The game the user stays on, or opened: its cover and every screenshot,
    // first. The game focused before is no longer first.
    void focus(const library::Entry& entry);
    // In a while, if the same game is still focused (the grid).
    void focusSoon();
    // Asked for and not on the card yet.
    bool coming(const std::string& url) const;
    void wantCovers();
    // Of the page after the one on the screen, once that one is whole.
    void wantAhead();
    struct Covers {
        size_t done = 0, total = 0;
        bool finished = false;
    };
    Covers coversProgress() const;
    void waitForCovers();
    void drawCoversNote(NVGcontext* vg, float x, float y);
    void drawEmptyNote(NVGcontext* vg, float x, float y);
    // The trackers of the page shown, when it is another page.
    void wantSources();
    std::string sourcesText(const library::Entry& entry, bool brief) const;
    // Where the details of a game stand: its sources, and (with the torrent's
    // prefetch) what else is fetched for it. The mark on its cover and row.
    library::FetchState fetchOf(const library::Entry& entry) const;
    // A row of the list: its badge, then its sources or the mark.
    std::string rowValue(size_t index) const;
    // The marks of the page drawn again: something fetched for it moved.
    void refreshFetch();
    std::string loadingText(const library::Entry& entry) const;

    void act(size_t index);
    library::Act actAt(size_t index) const;
    // The sheet, or the downloads room for what is in the queue.
    void download(size_t index);
    void play(const library::Entry& entry);
    void openDetails();
    // The file lists of the games on the screen, asked before Download.
    void wantTorrents();
    // The screenshots of the selected game, full screen.
    void openShots();
    void openOptions(size_t selected = 0);
    void openSort(std::function<void()> onBack = nullptr);
    void openHideFew(std::function<void()> onBack = nullptr);
    void openSearch();
    void askUrl();
    void askStatsUrl();
    void toggleView();
    void savePrefs();
};
