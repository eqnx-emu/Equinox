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

// What the room knows of each entry, in the catalog's order.
struct Mark {
    bool installed = false;
    Fit fit = Fit::Unknown;
};

struct Query {
    std::string search;  // in titles, developers, publishers and genres
    Sort sort = Sort::TitleAz;
    bool fitsOnly = false;
};

struct Arranged {
    std::vector<size_t> order;  // indexes into the catalog's entries
    size_t noSize = 0;          // left out by fitsOnly for having no size to judge
};

bool matches(const Entry& entry, const std::string& foldedSearch);

// `marks` has one per entry. Stable: equal ones stay in title order. Entries
// without the value a sort goes by come last, whichever way it runs.
Arranged arrange(const Catalog& catalog, const std::vector<Mark>& marks, const Query& query);

}  // namespace library
