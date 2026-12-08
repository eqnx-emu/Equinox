//
//  PcSaves.hpp
//  Equinox
//
//  Backup of the console games' saves (and, if asked, save states) on a paired
//  Solstice PC, and their restore from there. Borealis-free: the requests go
//  through a Link, which the app makes with libgamestream and the tests fake.
//
//  The PC keeps one folder per paired console. The console always wins: what
//  it sends becomes the PC's current file and the one before becomes one of
//  the PC's last 10 versions. Nothing is ever deleted on either side by this.
//

#pragma once

#include <atomic>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pcsaves {

// The host's own limits come in its caps; these are what Equinox sends at most.
constexpr uint64_t kChunk = 1024 * 1024;
constexpr uint64_t kMaxFile = 64ull * 1024 * 1024;
// Bytes in one name: the host adds ".part" and must stay under 255.
constexpr size_t kMaxName = 200;
// Seconds between two backups that run by themselves when Equinox opens.
constexpr int64_t kDailyGap = 24 * 60 * 60;

// "saves" or "states": the folder under Equinox's data root, and the host's kind.
extern const char* const kSaves;
extern const char* const kStates;

struct Entry {
    std::string path;  // relative, with '/'
    uint64_t size = 0;
    int64_t mtime = 0;  // seconds since 1970
    std::string sha256;
    int versions = 0;  // previous ones the host keeps
};

struct Version {
    std::string id;
    uint64_t size = 0;
    std::string sha256;  // "" from a host that does not send it
};

struct Caps {
    bool saves = false;
    uint64_t maxChunk = kChunk;
    uint64_t maxFile = kMaxFile;
    int versions = 0;
    // The PC has files to send (PcOutbox.hpp), read in parts of outboxChunk.
    bool outbox = false;
    uint64_t outboxChunk = 0;
};

// One answer of the host. status: the HTTP status, 0 when it was not reached.
struct Reply {
    int status = 0;
    std::string body;
    uint64_t total = 0;  // saves/get: the whole file's size
};

// The requests to one paired host. `action` is the part after /solstice/;
// `query` has the arguments already encoded.
class Link {
  public:
    virtual ~Link() = default;
    virtual Reply get(const std::string& action, const std::string& query) = 0;
    virtual Reply post(const std::string& action, const std::string& query, const std::string& body) = 0;
};

enum class Outcome {
    Done,
    Unreachable,   // no answer
    NotSupported,  // a host without these endpoints
    Busy,          // the host streams to someone: later
    Failed,
    Cancelled,
};

struct Result {
    Outcome outcome = Outcome::Done;
    int uploaded = 0;  // files the host had not got like this
    int same = 0;      // already there
    int skipped = 0;   // too big, or a name the host would refuse
    int failed = 0;
    uint64_t bytes = 0;
};

// MARK: - Words of the protocol

std::string encode(const std::string& text);
// kind=&console=[&path=]
std::string query(const std::string& kind, const std::string& console, const std::string& path = "");
// The same names the host accepts.
bool validPath(const std::string& path);
bool validConsole(const std::string& console);
// The text of each <tag>...</tag> inside `body`, in order, and the first one's
// with its entities undone ("" when there is none).
std::vector<std::string_view> blocks(std::string_view body, std::string_view tag);
std::string field(std::string_view block, std::string_view tag);
// status_code of a GameStream XML reply, 0 when there is none.
long xmlStatus(const std::string& body);
bool parseCaps(const std::string& body, Caps& caps);
std::vector<Entry> parseList(const std::string& body);
std::vector<Version> parseVersions(const std::string& body);
// "received" of a put's answer, also sent with a 409.
uint64_t parseReceived(const std::string& body);
bool parseChanged(const std::string& body);

// MARK: - Files here

// Lowercase hex, "" when the file cannot be read or *cancel turns true: it
// looks at it between blocks, so a stop never waits for a whole file.
std::string sha256File(const std::string& path, const std::atomic<bool>* cancel = nullptr);
// Every file under `dir`, with relative paths, sorted. Hidden names (".x")
// are left out, and so are names the host would refuse and files above
// `maxFile`, which count in *skipped. A stop (*cancel) ends it with what it
// found so far: the caller looks at *cancel.
std::vector<Entry> scan(const std::string& dir, uint64_t maxFile, int* skipped = nullptr,
                        const std::atomic<bool>* cancel = nullptr);
// What `local` has that the host does not have like this.
std::vector<Entry> changed(const std::vector<Entry>& local, const std::vector<Entry>& remote);
// A backup by itself is due: a day went by, or the clock went back.
bool due(int64_t last, int64_t now);
// "20261208-143000", local time: the folder of one restore's copies.
std::string stamp(std::time_t when);

// A backup stopped half way (a stream, a game, the app closed) waits in a
// file, so it runs again at the next chance, even after a restart.
struct Pending {
    bool all = false;
    std::vector<std::string> consoles;
    bool empty() const { return !all && consoles.empty(); }
};
std::string pendingPath(const std::string& root);
Pending readPending(const std::string& file);
// Adds to what already waits.
bool addPending(const std::string& file, const Pending& more);
// Takes out what just ran; the file goes when nothing is left.
bool clearPending(const std::string& file, const Pending& ran);
// <root>/<kind>/<console>/<path>
std::string localPath(const std::string& root, const std::string& kind, const std::string& console,
                      const std::string& path);
// Where a restore keeps what was here: <root>/saves/.before-restore/<stamp>/<kind>/<console>/<path>
std::string keptPath(const std::string& root, const std::string& stamp, const std::string& kind,
                     const std::string& console, const std::string& path);

// MARK: - With the host

Outcome outcomeOf(const Reply& reply);
// For a raw body (saves/get): the HTTP status alone, never the body.
Outcome statusOutcome(const Reply& reply);
Outcome caps(Link& link, Caps& out);
Outcome list(Link& link, const std::string& kind, const std::string& console, std::vector<Entry>& out);
Outcome versions(Link& link, const std::string& kind, const std::string& console, const std::string& path,
                 std::vector<Version>& out);

// Sends one file in chunks, then has the host check and keep it.
Outcome upload(Link& link, const std::string& kind, const std::string& console, const std::string& file,
               const Entry& entry, uint64_t chunk, const std::atomic<bool>* cancel, bool* changedOnHost = nullptr);

// Backs up one console's folders of `kinds`. progress(done, total) runs after
// each file.
Result backup(Link& link, const std::string& root, const std::string& console, const std::vector<std::string>& kinds,
              const Caps& caps, const std::atomic<bool>* cancel,
              const std::function<void(int done, int total)>& progress = nullptr);

// Brings `path` back from the host: its current file, or `version`. What is
// here goes to keptPath() first. `sha256`, when known, is checked.
Outcome restore(Link& link, const std::string& root, const std::string& kind, const std::string& console,
                const std::string& path, const std::string& version, const std::string& sha256,
                const std::string& stamp, const std::atomic<bool>* cancel);

}  // namespace pcsaves
