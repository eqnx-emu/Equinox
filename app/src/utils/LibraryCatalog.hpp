//
//  LibraryCatalog.hpp
//  Equinox
//
//  "My library": a catalog the user makes and keeps, a JSON array of games,
//  each with a magnet link or only its details. It comes from a URL the user types, or from a file
//  the user puts on the card. Equinox ships no catalog, no address and no
//  example of one. Everything in it is untrusted text.
//

#pragma once

#include "LibraryUrl.hpp"

#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace library {

constexpr size_t kMaxBytes = 64 * 1024 * 1024;  // of the JSON
constexpr size_t kMaxEntries = 50000;
constexpr int kMaxDepth = 16;  // of lists and objects inside one entry: a deeper one is left out
// Of an entry's "info_dict" once decoded: the torrent queue keeps no larger torrent.
constexpr size_t kMaxInfoDict = 4 * 1024 * 1024;
// Of the JSON of one entry: a longer one is left out. Room for an info_dict in base64.
constexpr size_t kMaxEntryBytes = 256 * 1024 + (kMaxInfoDict + 2) / 3 * 4;
constexpr size_t kMaxImageBytes = 2 * 1024 * 1024;  // of one cover or screenshot
constexpr uint64_t kMaxImageCache = 200ull * 1024 * 1024;  // of all the pictures kept
constexpr size_t kMaxTitle = 200;        // bytes of UTF-8, as the ones below
constexpr size_t kMaxField = 200;
constexpr size_t kMaxDescription = 4000;
constexpr size_t kMaxListItems = 16;     // genres, languages
constexpr size_t kMaxScreenshots = 8;
constexpr size_t kMaxUpdates = 200;  // of a game, newest first
constexpr size_t kMaxDlcs = 400;     // of a game, by title id
// The title id of a game's update is the game's with this bit set; the title
// id of its DLC has the game's high bits and a small index in the low ones.
constexpr uint64_t kUpdateBit = 0x800;

// What stays in memory of every game: what the lists, the search, the orders
// and the badges read. The rest is in the file, where `offset` says.
struct Entry {
    std::string title;   // required; shown as cleanTitle() leaves it
    // The v1 info hash of its magnet, in hex: what the torrent queue calls it.
    // Empty when the entry has no magnet: it is only shown.
    std::string id;
    // Everything below is optional: absent, null or of the wrong type, it is
    // empty and the entry stays.
    std::string size;    // as written
    uint64_t bytes = 0;  // what sizeBytes reads in it: an estimate, 0 when it cannot be read
    int year = 0;
    std::string cover;     // http or https only
    uint64_t titleId = 0;  // 16 hex digits, or 0
    std::string key;       // searchKey(): what the search looks in
    uint32_t rank = 0;     // its place in title order; equal titles share one
    uint64_t offset = 0;   // of its JSON in the file it was read from
    uint32_t length = 0;
    // What the catalog says of its swarm, -1 when it says nothing: shown at
    // once, and no tracker is asked for it. "seeders" (or "seeds"; "peers" or
    // "peer_count" when only that is given) and "leechers" (or "leeches").
    int32_t seeders = -1, leechers = -1;
    // "topic_id": the game's number where the catalog comes from, which the
    // statistics are kept by (LibraryStats.hpp). 0 without one.
    uint64_t topic = 0;
    // Only a file source lists it (addFileGames): no line of the catalog, no magnet,
    // no cover. It is keyed by its TitleID.
    bool fileOnly = false;
    // "latest_version": the newest version of its update that the catalog
    // knows (titledb's raw number, as the console keeps it). 0: none known.
    uint32_t latestVersion = 0;
};

// One update of a game, as the catalog lists it.
struct Update {
    uint32_t version = 0;
    std::string date;  // "YYYY-MM-DD", or empty
};

// One DLC of a game, as the catalog lists it. version 0: not known.
struct Dlc {
    uint64_t titleId = 0;
    std::string name;
    uint32_t version = 0;
};

// The rest of an entry, read from the file when the game is on the screen.
struct Details {
    std::string magnet;  // optional: empty when the entry has none
    std::vector<std::string> genre, interfaceLang, voiceLang;
    std::string developer, publisher, performance, description;
    std::vector<std::string> screenshots;  // http or https only
    // "info_dict": the bencoded info dictionary of its torrent, in base64.
    // Kept only when its SHA-1 is the magnet's info hash and it fits
    // kMaxInfoDict: the file list without asking any peer.
    std::vector<uint8_t> infoDict;
    bool infoDictRefused = false;  // one was there and was not usable
    // "updates" (newest first) and "dlcs" (by title id): what the catalog says
    // exists, not what is installed. Empty when the catalog has none.
    std::vector<Update> updates;
    std::vector<Dlc> dlcs;
};

// What the console has installed, by title id: a game, its update or a DLC,
// with the version it is at. Read once per open and after each install.
using InstalledVersions = std::unordered_map<uint64_t, uint32_t>;

// True when the game is installed and its newest known version is past the
// update the console has (none: 0). A game that is not installed has no update
// to show; one with no known version has none either.
bool updateAvailable(const Entry& entry, bool installed, const InstalledVersions& versions);

struct Catalog {
    std::vector<Entry> entries;  // by title
    // No title, a magnet that is there and not usable, a repeat, over
    // kMaxEntryBytes, or past kMaxEntries.
    size_t ignored = 0;
};

enum class Problem {
    None,
    Network,   // the URL did not answer, or answered with an error
    TooLarge,  // over kMaxBytes
    NotJson,
    NotList,   // JSON, but not an array
    Unreadable,  // the file on the card could not be read
};

// The file is read a piece at a time and each entry is interpreted on its
// own: the memory taken follows the number of games, not the size of the file.
Problem parseFile(const std::string& path, Catalog& out);
// The same over a text in memory.
Problem parse(const std::string& text, Catalog& out);

// The details of `entry`, from the file (or the text) it was read from. False
// when they are not there any more: the file is another one.
bool readDetails(const std::string& path, const Entry& entry, Details& out);
bool detailsIn(const std::string& text, const Entry& entry, Details& out);

// Title, developer, publisher and genres, folded, a line each. The title is
// the one shown; `written`, when it is another, comes last, so a search for
// a tag that is not shown still finds the game.
std::string searchKey(const std::string& title, const std::string& developer, const std::string& publisher,
                      const std::vector<std::string>& genre, const std::string& written = "");

// The title without its tags in square brackets ("[NSP]", "[v1.2.0]"), with
// the spaces they leave put right. A bracket that never closes stays, and so
// does a title that is only tags.
std::string cleanTitle(const std::string& title);

// What the room calls an entry: its id, or, without a magnet, a key of its
// own made from where it sits in the file, so two of them never share one.
std::string entryKey(const Entry& entry);

// The games that only a file source lists, as entries of `catalog` (its games
// with a file, from library::files::gamesOf): one each, no cover, in title order.
// Those an earlier call added are taken out first, so a source that is gone
// leaves no game; a game the catalog has is not added again. Returns how many
// were added.
size_t addFileGames(Catalog& catalog, const std::vector<std::pair<uint64_t, std::string>>& games);

// Lower case and without accents, for comparing and searching: Latin and
// Cyrillic letters; everything else as it is.
std::string fold(const std::string& text);

// "14.4 GB", "850 MB", "14,4 GB", "700MiB": in bytes, by 1024. 0 when it
// cannot be read.
uint64_t sizeBytes(const std::string& text);

enum class Sort {
    TitleAz,
    TitleZa,
    YearNew,
    YearOld,
    SizeBig,
    SizeSmall,
    InstalledLast,
    InstalledFirst,
    FitsFirst,
    SourcesMost,  // by the sources kept (LibrarySources.hpp); the ones without come last
};

// How the room is shown: kept between runs. The search is not.
constexpr int kHideFewDefault = 3;
constexpr int kMaxHideFew = 1000;
struct Prefs {
    bool grid = false;
    Sort sort = Sort::TitleAz;
    bool fitsOnly = false;
    bool updatesOnly = false;  // only the installed games with an update to install
    // Games with at most this many sources are not listed (LibraryQuery's
    // fewSources); 0 lists them all. "hide_few" in settings.json.
    int hideFew = kHideFewDefault;
};

enum class Source { None, Url, Card };

// What the trackers of a game said of it, kept by info hash.
struct Sources {
    int seeders = -1;  // complete; -1: no tracker of it answered
    int leechers = -1;
    int downloads = -1;
    std::time_t at = 0;  // when they were asked; 0: never
    // Peers a tracker gave in an announce, when it says no counts: at least
    // that many in the swarm, seeds or not. -1: none known.
    int peers = -1;
};
using SourcesById = std::unordered_map<std::string, Sources>;
constexpr size_t kMaxSources = 5000;  // kept: the ones asked last

// Where things are, under the app's data folder.
std::string folder();        // <data>/library
std::string userFile();      // <folder>/library.json: the user's, never written
std::string settingsFile();  // <folder>/settings.json: the URL and how the room is shown

// The body of `url` into the file `path`, stopping past kMaxBytes: None,
// Network or TooLarge.
using Fetch = std::function<Problem(const std::string& url, const std::string& path)>;

struct Loaded {
    Source source = Source::None;
    Catalog catalog;
    std::string file;                 // the one the catalog was read from, where the details are
    Problem problem = Problem::None;  // of this read; the catalog may be an older copy
    std::time_t readAt = 0;           // when the catalog shown was read; 0 without one
    bool stale = false;               // an older copy is shown: the read failed
    std::string stamp;                // Card: Store::cardStamp() when it was read
};

// One library folder. Plain files, no thread of its own.
class Store {
  public:
    explicit Store(std::string folder = library::folder());

    std::string url() const;
    // Empty forgets it. False when it is not a valid URL or cannot be saved.
    // Another address than before: the copy kept of the old one is deleted.
    bool setUrl(const std::string& url);

    // The address of the statistics (LibraryStats.hpp), as url() and setUrl()
    // do: another one than before deletes the copy kept of the old one.
    std::string statsUrl() const;
    bool setStatsUrl(const std::string& url);

    Prefs prefs() const;
    bool setPrefs(const Prefs& prefs);

    // With a URL, the URL: the copy kept of it, with no request at all. It is
    // downloaded only when `refresh` asks, or when there is no copy to read
    // (the first time, or a copy that is damaged); a download that fails
    // leaves the copy as it was. Without a URL, the file on the card. The two
    // are never mixed.
    Loaded load(bool refresh, const Fetch& fetch) const;
    // The size and date of the file on the card, or empty without one: the
    // same stamp, the same catalog.
    std::string cardStamp() const;

    // Where the picture of `url` is kept once downloaded.
    std::string imagePath(const std::string& url) const;
    // Removes the oldest kept pictures until they take `most` bytes or less.
    // What they take after.
    uint64_t trimImages(uint64_t most = kMaxImageCache) const;
    void clearImages() const { trimImages(0); }

    // <folder>/cache/sources.json. Empty when there is none or it is damaged.
    SourcesById sources() const;
    // The kMaxSources asked last.
    bool setSources(const SourcesById& all) const;

    std::string userFile() const { return folder_ + "/library.json"; }
    // The statistics on the card, beside library.json: the user's, never written.
    std::string userStatsFile() const { return folder_ + "/library_stats.json"; }
    // The copy kept of the statistics of the address, and that address.
    std::string statsCacheFile() const { return folder_ + "/cache/stats.json"; }
    std::string statsCacheUrlFile() const { return folder_ + "/cache/stats.url"; }

  private:
    std::string folder_;
    std::string cacheFile() const { return folder_ + "/cache/catalog.json"; }
    std::string cacheUrlFile() const { return folder_ + "/cache/catalog.url"; }
};

}  // namespace library
