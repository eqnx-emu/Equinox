//
//  LibraryQuery.hpp
//  Equinox
//
//  What the library room shows of a catalog: whether a game fits on the
//  disks, the search, the "only what fits" filter and the order. No I/O.
//

#pragma once

#include "LibraryCatalog.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace library {

// The internal memory keeps this much free whatever is installed: the
// installer's own margin (InstallService::kInternalMargin).
constexpr uint64_t kInternalMargin = 512ull * 1024 * 1024;

// Free bytes. `card` is where downloads go, and the card's installs.
struct Space {
    uint64_t card = 0;
    bool hasInternal = false;  // not on a PC
    uint64_t internal = 0;
};

enum class Fit {
    Unknown,       // no size that can be read
    NotNeeded,     // installed already
    Both,          // installs on the card or on the internal memory
    CardOnly,
    InternalOnly,
    DownloadOnly,  // the download fits (or is there); no install does
    No,            // not even the download
};

struct Fitting {
    Fit fit = Fit::Unknown;
    uint64_t missing = 0;  // No: what the card lacks for the download
};

// The download goes whole to the card and is installed from there, so an
// install on the card needs the game twice until the download is deleted.
//   size:       of the game, from the catalog's text: an estimate
//   toDownload: what is still to come of it: `size` when not in the queue,
//               what is left of a torrent in it, 0 once downloaded
//   committed:  what the other torrents of the queue will still write
Fitting fitOf(uint64_t size, uint64_t toDownload, uint64_t committed, const Space& space);

inline bool fits(Fit fit) { return fit == Fit::Both || fit == Fit::CardOnly || fit == Fit::InternalOnly; }

enum class Where { Card, Internal };

// What the download dialog does about where the game installs.
enum class Offer {
    Choose,    // it fits on both: the user says where, the card first
    Card,      // only there: no question, the dialog says so
    Internal,
    None,      // on neither, or nobody knows: nothing is decided now
};
inline Offer offerOf(Fit fit) {
    return fit == Fit::Both ? Offer::Choose
           : fit == Fit::CardOnly ? Offer::Card
           : fit == Fit::InternalOnly ? Offer::Internal
                                      : Offer::None;
}

// What happens when a downloaded game is installed.
enum class InstallStep {
    Install,     // on `where`
    Ask,         // nothing was chosen and it fits on both
    OfferOther,  // the place chosen has no room any more and `where`, the other one, has: never moved unasked
    NoSpace,     // `where` is the place that was chosen, or the card
};
struct InstallPlan {
    InstallStep step = InstallStep::NoSpace;
    Where where = Where::Card;
};
// size: of the packages, which are on the card already. cardKnown false: the
// console does not say what is free there, and the install is tried.
// chosen: what was said with the download, or null.
InstallPlan installPlan(uint64_t size, bool cardKnown, const Space& space, const Where* chosen);

// The download sheet: the files of a torrent, the ones the user left on,
// and where their packages can install.
struct PickFile {
    uint64_t size = 0;
    bool package = false;  // installs on the console (.nsp, .nsz)
};
struct Picked {
    size_t files = 0;
    uint64_t bytes = 0;     // of the files that are on: what the download writes
    uint64_t packages = 0;  // of the ones among them that install
};
// `on` has one per file; a shorter one leaves the rest off.
Picked pickedOf(const std::vector<PickFile>& files, const std::vector<bool>& on);

// The same rule as fitOf, over what was picked instead of the catalog's
// estimate: the download goes whole to the card, an install there needs the
// packages once more, one on the internal memory keeps kInternalMargin free.
// `stream`, installed as it downloads: only the files that are not packages
// reach the card, and the packages need their size on the place they install
// plus kInternalMargin there, the card included: what fails for room in the
// middle cannot be read again from the card, it is downloaded again.
struct Disks {
    bool download = false;         // the card takes the download
    uint64_t downloadMissing = 0;  // what it lacks for it
    bool asked = false;            // there is a place to say: packages picked, on a card that takes the download
    bool card = false, internal = false;  // may be chosen
    uint64_t cardMissing = 0, internalMissing = 0;  // what each lacks
};
Disks disksFor(const Picked& picked, uint64_t committed, const Space& space, bool stream = false);
// Where it installs: `wanted` while that place may be chosen, else the other
// one. False when neither may, or nothing is asked: nothing is said then.
bool placeFor(const Disks& disks, Where wanted, Where& place);

// What the room knows of each entry, in the catalog's order.
struct Mark {
    bool installed = false;
    Fit fit = Fit::Unknown;
    int seeders = -1;  // as kept, whatever its age: -1 without
    int peers = -1;    // without seeders: the peers an announce gave; 0 says the torrent looks dead
    bool queued = false;  // fetching, in the queue, downloaded or installing: never hidden
    bool spared = false;  // on the screen when its number came: hidden only at the next page or load
    bool sourced = false;  // a file of one of the user's file sources matches it (LibraryFiles.hpp)
    bool update = false;  // installed on the console, with a newer update to install (updateAvailable)
};

// Hidden by Query::hideFew (0: never): the seeders known and at most `limit`,
// or no seeders known and a tracker that gave no peer at all. Unknown counts
// ("…", "?") and peers alone ("5+ peers") say nothing of the seeds: listed.
// What is installed or in the queue is always listed.
bool fewSources(const Mark& mark, int limit);

struct Query {
    std::string search;  // in titles, developers, publishers and genres
    Sort sort = Sort::TitleAz;
    bool fitsOnly = false;
    int hideFew = 0;
    // Only the games a file source has a file of (installed and queued ones stay).
    bool onlySourced = false;
    bool updatesOnly = false;  // only the games with an update to install
};

// Whether the order or the filter read the marks.
inline bool readsMarks(const Query& query) {
    return query.fitsOnly || query.updatesOnly || query.hideFew > 0 || query.onlySourced ||
           query.sort == Sort::InstalledFirst ||
           query.sort == Sort::InstalledLast || query.sort == Sort::FitsFirst;
}

struct Arranged {
    std::vector<size_t> order;  // indexes into the catalog's entries
    size_t noSize = 0;          // left out by fitsOnly for having no size to judge
    size_t fewHidden = 0;       // left out by hideFew (of the ones the search found)
    size_t spared = 0;          // listed only for being `spared`: they go at the next page or load
};

// In one line of the entry's key.
bool matches(const Entry& entry, const std::string& foldedSearch);

// `marks` has one per entry. Stable: equal ones stay in title order. Entries
// without the value a sort goes by come last, whichever way it runs.
Arranged arrange(const Catalog& catalog, const std::vector<Mark>& marks, const Query& query);

// The room shows the arranged games a page at a time.
struct Page {
    size_t page = 0;   // from 0
    size_t pages = 1;  // at least one, also with nothing to show
    size_t first = 0;  // position of its first game in the order
    size_t count = 0;  // games on it: the last page may have fewer
};

// The page `page` of `items` games, `perPage` to a page; past the end, the last.
Page pageAt(size_t items, size_t perPage, size_t page);

// Where the room stands after the order changed: the page, and the position
// in the order of the game to select.
//   reset: the user changed the search, the filter or the order: page 1,
//          first game.
//   else:  the selected game keeps the selection, on whatever page it is
//          now; when it left the list, the page stays (or the last one) and
//          its first game is selected.
struct Place {
    size_t page = 0;
    size_t position = 0;
};
Place placeAfter(const Catalog& catalog, const Arranged& arranged, const std::string& selectedId,
                 size_t perPage, size_t page, bool reset);

// The screenshots of a game full screen, one at a time. A step (-1 or 1)
// from `at` among `count` stops at the first and at the last: it does not go
// round, so "8 of 8" is the end.
size_t shotStep(size_t at, size_t count, int direction);

// The pictures kept decoded: the one shown and the one on each side of it.
struct ShotWindow {
    size_t first = 0, count = 0;
    bool has(size_t index) const { return index >= first && index - first < count; }
};
ShotWindow shotWindow(size_t at, size_t count);

}  // namespace library
