//
//  LibraryFiles.hpp
//  Equinox
//
//  "My library" as a file source: the user adds the address of an index (a
//  JSON list of .nsp and .nsz files, in the shape the Tinfoil shops use, see
//  docs/library-catalog.md). Each file is matched to a game of the catalog
//  by its TitleID; the catalog is only the showcase (cover, name, details).
//  An update or a DLC is matched to its base game by the TitleID's low bits.
//
//  Pure logic: no network and no card here, so the PC tests cover it. The
//  fetch lives in LibraryFilesFetch, the install in library_files_runner.
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace library::files {

constexpr size_t kMaxIndexBytes = 8 * 1024 * 1024;  // of one index, as downloaded
constexpr size_t kMaxIndexFiles = 50000;             // of all the indexes together
constexpr size_t kMaxSourceUrls = 8;                 // addresses the user keeps
constexpr size_t kMaxDirectories = 64;               // of one index
constexpr size_t kMaxUrlBytes = 2048;                // of one file's address
constexpr int kMaxDirectoryDepth = 2;                // directories inside directories (premise: see PR #134)

// What a TitleID is, by its low 12 bits (the same rule as the catalog's):
// 0 a base game, 0x800 an update, 0x001..0x7FF a DLC, anything else unknown.
enum class Kind { Base, Update, Dlc, Unknown };
Kind kindOf(uint64_t titleId);
// The base game's TitleID of a base, an update or a DLC; 0 for an unknown one.
uint64_t baseOf(uint64_t titleId);

// 16 hex digits, either case, as a number. False otherwise.
bool parseTitleId(const std::string& text, uint64_t& out);

// The last path segment of `url`, percent-decoded: the file's name.
std::string fileNameOf(const std::string& url);
// What a file's name says in its brackets: "[0100ABC000000000]" and "[v65536]",
// and a name that ends in .nsp or .nsz. False when the name is not a package
// with a TitleID (it cannot be matched to a game, so it is left out).
struct NameInfo {
    uint64_t titleId = 0;
    uint32_t version = 0;  // 0 when the name gives none
    bool nsz = false;      // .nsz (compressed), else .nsp
};
bool parseName(const std::string& name, NameInfo& out);

// An address as the index gives it: absolute (http or https), or relative to
// the index's address (a leading "/" keeps its host). Spaces are written as
// %20. False when the result is not http or https, or too long.
bool resolveUrl(const std::string& indexUrl, const std::string& ref, std::string& out);
// The address without its user and password, for the log and the screen.
std::string redact(const std::string& url);
// "https://host:port": the scheme and the host, no path and no user. The key
// the download queue keeps a host's state under.
std::string hostOf(const std::string& url);

// A package the index lists that matches a game.
struct IndexFile {
    std::string url;   // resolved, with any user and password: fetched, never shown
    std::string name;  // the file's name
    uint64_t size = 0;
    uint64_t titleId = 0;
    uint64_t base = 0;  // the base game it belongs to (baseOf)
    Kind kind = Kind::Base;
    uint32_t version = 0;
    bool nsz = false;
    std::string index;  // the index it came from, redacted
    std::string source;  // sourceIdOf of the configured address it is listed under
};

struct Parsed {
    std::vector<IndexFile> files;
    std::vector<std::string> directories;  // resolved addresses of more indexes
    size_t skipped = 0;                    // without a size, a name, or a TitleID
    bool truncated = false;                // past kMaxIndexFiles
};

// The index as the JSON text it was downloaded as. False when it is not a
// JSON object with a "files" or a "directories" list. A missing "files" is an
// empty list.
bool parseIndex(const std::string& json, const std::string& indexUrl, Parsed& out);

// What the user keeps: the addresses of the indexes, and whether the room
// shows every game or only the ones with a file. Kept in cache/file_sources.json
// (cache/sources.json is the trackers' list, LibrarySources).
struct Sources {
    std::vector<std::string> urls;
    bool showAll = false;
};
bool loadSources(const std::string& file, Sources& out);
// What became of a save. Saved: the new list is on the card. Unchanged: the old list is still
// there and the new one is not kept. Pending: the old list was removed and the new one could
// not take its name, so it waits in file.tmp; loadSources takes it at the next read, so it counts
// as saved.
enum class SaveResult { Saved, Unchanged, Pending };

// The file calls of a save. The app uses the standard ones; tests pass their own.
struct FileOps {
    int (*remove)(const char*);
    int (*rename)(const char*, const char*);
};

SaveResult saveSources(const std::string& file, const Sources& sources);
SaveResult saveSourcesWith(const std::string& file, const Sources& sources, const FileOps& ops);

// The files of every index together, by base game.
class Matches {
  public:
    void add(const std::vector<IndexFile>& files);
    // The files of `base`, newest version first, then by name. Empty when none.
    std::vector<const IndexFile*> of(uint64_t base) const;
    bool has(uint64_t base) const;
    size_t size() const { return files_.size(); }
    const std::vector<IndexFile>& all() const { return files_; }

  private:
    std::vector<IndexFile> files_;
    std::map<uint64_t, std::vector<size_t>> byBase_;
};

// The games of the files, one per base TitleID: (base, title). The title is the
// name of the base game's file (else of another file of it) without its
// extension; the catalog takes its tags out (cleanTitle). Newest version or not, it is one game.
std::vector<std::pair<uint64_t, std::string>> gamesOf(const Matches& matches);

// The range a read asks for: bytes from..until-1, as the Range header writes it.
std::string rangeHeader(uint64_t from, uint64_t until);
// A name for the cache of an index address (its hash, in hex).
std::string cacheName(const std::string& url);

// The id of a configured address: the hash of the address with no user or
// password in it. Files carry it, and the queue keeps it instead of the address.
std::string sourceIdOf(const std::string& source);

// The JSON of the index at `url`; false when there is none.
using IndexLoader = std::function<bool(const std::string& url, std::string& json)>;

// Every file of the sources at `urls` and of the directories inside them: each
// address is read once and at most kMaxDirectoryDepth levels down. Each file
// carries the id of the source it came under.
Matches collect(const std::vector<std::string>& urls, const IndexLoader& load);

}  // namespace library::files
