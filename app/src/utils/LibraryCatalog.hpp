//
//  LibraryCatalog.hpp
//  Equinox
//
//  "My library": a catalog the user makes and keeps, a JSON array of games
//  with a magnet link each. It comes from a URL the user types, or from a file
//  the user puts on the card. Equinox ships no catalog, no address and no
//  example of one. Everything in it is untrusted text.
//

#pragma once

#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

namespace library {

constexpr size_t kMaxBytes = 4 * 1024 * 1024;  // of the JSON
constexpr size_t kMaxEntries = 5000;
constexpr size_t kMaxImageBytes = 2 * 1024 * 1024;  // of one cover or screenshot
constexpr uint64_t kMaxImageCache = 200ull * 1024 * 1024;  // of all the pictures kept
constexpr size_t kMaxTitle = 200;        // bytes of UTF-8, as the ones below
constexpr size_t kMaxField = 200;
constexpr size_t kMaxDescription = 4000;
constexpr size_t kMaxListItems = 16;     // genres, languages
constexpr size_t kMaxScreenshots = 8;
constexpr size_t kMaxUrl = 1024;

struct Entry {
    std::string title;   // required
    std::string magnet;  // required: a link with a v1 info hash
    std::string id;      // that hash, in hex: what the torrent queue calls it
    // Everything below is optional: absent, null or of the wrong type, it is
    // empty and the entry stays.
    std::string size;    // as written
    uint64_t bytes = 0;  // what sizeBytes reads in it: an estimate, 0 when it cannot be read
    int year = 0;
    std::vector<std::string> genre, interfaceLang, voiceLang;
    std::string developer, publisher, performance, description;
    std::string cover;                     // http or https only
    std::vector<std::string> screenshots;  // the same
    uint64_t titleId = 0;                  // 16 hex digits, or 0
};

struct Catalog {
    std::vector<Entry> entries;  // by title
    size_t ignored = 0;          // no title, no usable magnet, a repeat, or past kMaxEntries
};

enum class Problem {
    None,
    Network,   // the URL did not answer, or answered with an error
    TooLarge,  // over kMaxBytes
    NotJson,
    NotList,   // JSON, but not an array
    Unreadable,  // the file on the card could not be read
};

Problem parse(const std::string& text, Catalog& out);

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
};

// How the room is shown: kept between runs. The search is not.
struct Prefs {
    bool grid = false;
    Sort sort = Sort::TitleAz;
    bool fitsOnly = false;
};

enum class Source { None, Url, Card };

// Where things are, under the app's data folder.
std::string folder();        // <data>/library
std::string userFile();      // <folder>/library.json: the user's, never written
std::string settingsFile();  // <folder>/settings.json: the URL and how the room is shown

// http:// or https://, at most kMaxUrl, no spaces or control characters.
bool validUrl(const std::string& url);

// Body of `url` into `body`, stopping past kMaxBytes. False on any failure.
using Fetch = std::function<bool(const std::string& url, std::string& body)>;

struct Loaded {
    Source source = Source::None;
    Catalog catalog;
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
    // Removes kept pictures the catalog no longer names.
    void pruneImages(const Catalog& catalog) const;
    // Removes the oldest kept pictures until they take `most` bytes or less.
    // What they take after.
    uint64_t trimImages(uint64_t most = kMaxImageCache) const;
    void clearImages() const { trimImages(0); }

    std::string userFile() const { return folder_ + "/library.json"; }

  private:
    std::string folder_;
    std::string cacheFile() const { return folder_ + "/cache/catalog.json"; }
    std::string cacheUrlFile() const { return folder_ + "/cache/catalog.url"; }
};

}  // namespace library
