//
//  torrent_service.cpp
//  Equinox
//

#include "torrent_service.hpp"

#include "emu/DataRoot.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "install/stream_buffer.hpp"
#include "install_service.hpp"
#include "torrent/core/client_identity.h"
#include "torrent/core/dht.h"
#include "torrent/core/magnet.h"
#include "torrent/core/metadata_fetch.h"
#include "torrent/core/torrent.h"
#include "torrent/core/util.h"

#include <borealis.hpp>
#include <curl/curl.h>
#include <jansson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#if defined(PLATFORM_SWITCH)
#include <malloc.h>
#include <switch.h>
extern "C" void equinox_log_socket_config(void);  // app/src/switch/app_init.c
extern "C" char* fake_heap_start;
extern "C" char* fake_heap_end;
#endif

namespace fs = std::filesystem;

namespace {

constexpr auto kProgressEvery = std::chrono::milliseconds(500);
constexpr auto kCheckpointEvery = std::chrono::seconds(15);
constexpr auto kSaveEvery = std::chrono::seconds(2);
// A direct peer that dropped is dialed again after this.
constexpr auto kDirectPeersEvery = std::chrono::seconds(30);
// What a suspend gives a metadata fetch to stop before it goes on without it.
constexpr auto kFetchStopWait = std::chrono::seconds(2);
// Peers asked at once for a file list; fewer while a download runs, whose
// engine has the connections.
constexpr uint32_t kFetchSlots = METADATA_MAX_SLOTS;
constexpr uint32_t kFetchSlotsDownloading = 4;
constexpr const char* kPartSuffix = ".part";
constexpr const char* kCheckpointFile = "bitfield";
constexpr const char* kQueueFile = "queue.json";
constexpr char kCheckpointMagic[8] = {'E', 'Q', 'T', 'O', 'R', '1', 0, 0};

// The engine's lines also go to torrent.log, in the scheme of library.log:
// stamped with the seconds since start, appended in batches, one older file
// kept. No addresses or file names: the engine logs tags and indexes.
#if defined(PLATFORM_SWITCH)
constexpr const char* kTorrentLog = "sdmc:/equinox/torrent.log";
#endif
constexpr size_t kLogPendingMax = 64 * 1024;
constexpr uintmax_t kLogFileMax = 2 * 1024 * 1024;
constexpr auto kLogFlushEvery = std::chrono::seconds(2);

std::mutex logLock;      // pending, logPath, lastFlush
std::mutex logFileLock;  // the file; taken before logLock
std::string logPending;
unsigned logDropped = 0;  // lines lost to a full buffer, told in the next one
fs::path logPath;
std::chrono::steady_clock::time_point logStart = std::chrono::steady_clock::now();
std::chrono::steady_clock::time_point logLastFlush = logStart;

void setLogPath(const std::string& stateDir) {
    std::lock_guard<std::mutex> guard(logLock);
#if defined(PLATFORM_SWITCH)
    (void)stateDir;
    logPath = kTorrentLog;
#else
    logPath = emu::fromUtf8(stateDir + "/torrent.log");
#endif
}

// Writes what is pending; unless `wait`, skipped while another thread writes.
void flushLog(bool wait) {
    std::unique_lock<std::mutex> file(logFileLock, std::defer_lock);
    if (wait)
        file.lock();
    else if (!file.try_lock())
        return;
    std::string out;
    fs::path path;
    {
        std::lock_guard<std::mutex> guard(logLock);
        out.swap(logPending);
        path = logPath;
        logLastFlush = std::chrono::steady_clock::now();
    }
    if (out.empty() || path.empty()) return;
    std::error_code ec;
    const uintmax_t size = fs::file_size(path, ec);
    if (!ec && size > kLogFileMax) {
        fs::path old = path;
        old.replace_extension(".old.log");
        fs::remove(old, ec);
        fs::rename(path, old, ec);
    }
    std::ofstream file_out(path, std::ios::binary | std::ios::app);
    if (file_out) file_out.write(out.data(), static_cast<std::streamsize>(out.size()));
}

void logLine(const char* line) {
    // nxlink keeps debug: at info each line would cost the engine thread
    // milliseconds there. The file below has every line.
    brls::Logger::debug("Torrent: {}", line);
    const auto now = std::chrono::steady_clock::now();
    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - logStart).count();
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "[%lld.%03lld] ", ms / 1000, ms % 1000);
    bool flush = false;
    {
        std::lock_guard<std::mutex> guard(logLock);
        if (logPending.size() + std::strlen(stamp) + std::strlen(line) + 1 > kLogPendingMax) {
            logDropped++;
        } else {
            if (logDropped) {
                char note[64];
                std::snprintf(note, sizeof(note), "%s[log] dropped %u lines\n", stamp, logDropped);
                logPending += note;
                logDropped = 0;
            }
            logPending += stamp;
            logPending += line;
            if (logPending.empty() || logPending.back() != '\n') logPending += '\n';
        }
        // Summaries end a burst: written at once, so a crash keeps them.
        flush = now - logLastFlush >= kLogFlushEvery || logPending.size() >= kLogPendingMax / 2 ||
                std::strstr(line, "summary") != nullptr;
    }
    if (flush) flushLog(false);
}

bool running(TorrentState state) {
    return state == TorrentState::Queued || state == TorrentState::Verifying ||
           state == TorrentState::Running;
}

std::vector<uint8_t> readFile(const std::string& path, size_t limit) {
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    std::vector<uint8_t> data;
    char chunk[16 * 1024];
    while (in.read(chunk, sizeof(chunk)) || in.gcount() > 0) {
        data.insert(data.end(), chunk, chunk + in.gcount());
        if (data.size() > limit) return {};
    }
    return data;
}

// On the card before it returns: the rename that follows must not be able to
// outlive the bytes it names.
bool writeFile(const std::string& path, const void* data, size_t size) {
#ifdef _WIN32
    FILE* file = _wfopen(emu::fromUtf8(path).c_str(), L"wb");
#else
    FILE* file = fopen(path.c_str(), "wb");
#endif
    if (!file) return false;
    bool written = fwrite(data, 1, size, file) == size && fflush(file) == 0;
#ifdef _WIN32
    written = written && _commit(_fileno(file)) == 0;
#else
    written = written && fsync(fileno(file)) == 0;
#endif
    return fclose(file) == 0 && written;
}

uint32_t bitfieldSize(const metainfo_t& mi) { return (mi.num_pieces + 7) / 8; }

// MARK: - The torrents of magnet links, kept
//
// <state>/meta/<info hash>.torrent: what a magnet link was turned into, kept
// as soon as a peer sent it, also when the sheet that asked was cancelled. The
// sheet opens from it at once and the queue does not ask the peers again. Its
// own folder, never a file of the user's. The oldest used go past these.

std::string metaPath(const std::string& stateDir, const std::string& id) {
    return stateDir + "/meta/" + id + ".torrent";
}

// A torrent whose info dictionary is the one of `id`.
bool torrentOf(const std::vector<uint8_t>& data, const std::string& id) {
    metainfo_t mi{};
    if (data.empty() || !metainfo_parse(data.data(), data.size(), &mi)) return false;
    char hex[41];
    hex20(hex, mi.info_hash);
    metainfo_free(&mi);
    return id == hex;
}

// Empty when there is none; one that is damaged or not of `id` goes.
std::vector<uint8_t> loadMeta(const std::string& stateDir, const std::string& id) {
    const std::string path = metaPath(stateDir, id);
    std::error_code ec;
    if (!fs::exists(emu::fromUtf8(path), ec)) return {};
    std::vector<uint8_t> data = readFile(path, TorrentService::kMaxTorrentFileSize);
    if (!torrentOf(data, id)) {
        brls::Logger::warning("TorrentService: kept torrent of {} is not it; asked again", id);
        fs::remove(emu::fromUtf8(path), ec);
        return {};
    }
    fs::last_write_time(emu::fromUtf8(path), fs::file_time_type::clock::now(), ec);  // used: kept longer
    return data;
}

// True when kept; trimMeta then keeps the folder within its limits.
bool saveMeta(const std::string& stateDir, const std::string& id, const std::vector<uint8_t>& data) {
    if (!torrentOf(data, id)) return false;
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(stateDir + "/meta"), ec);
    if (!writeFile(metaPath(stateDir, id), data.data(), data.size())) {
        brls::Logger::warning("TorrentService: could not keep the torrent of {}", id);
        return false;
    }
    return true;
}

// The most recently used first; the rest past the limits go, but never one of
// `keep` (the games of the page on the screen).
void trimMeta(const std::string& stateDir, const std::vector<std::string>& keep) {
    const fs::path folder = emu::fromUtf8(stateDir + "/meta");
    std::error_code ec;
    struct Kept {
        fs::path path;
        fs::file_time_type at;
        uintmax_t size;
    };
    std::vector<Kept> kept;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder, ec)) {
        if (entry.path().extension() != ".torrent") continue;
        std::error_code one;
        kept.push_back({entry.path(), fs::last_write_time(entry.path(), one), fs::file_size(entry.path(), one)});
    }
    std::sort(kept.begin(), kept.end(), [](const Kept& a, const Kept& b) { return a.at > b.at; });
    uintmax_t bytes = 0;
    for (size_t i = 0; i < kept.size(); i++) {
        bytes += kept[i].size;
        if ((i >= TorrentService::kKeptTorrents || bytes > TorrentService::kKeptTorrentBytes) &&
            std::find(keep.begin(), keep.end(), kept[i].path.stem().string()) == keep.end())
            fs::remove(kept[i].path, ec);
    }
}

// magic, info hash, piece count (little endian), then the have-bitfield.
std::vector<uint8_t> loadCheckpoint(const std::string& path, const metainfo_t& mi) {
    const size_t header = sizeof(kCheckpointMagic) + sizeof(mi.info_hash) + 4;
    const std::vector<uint8_t> data = readFile(path, header + bitfieldSize(mi));
    if (data.size() != header + bitfieldSize(mi)) return {};
    const uint8_t* p = data.data();
    if (memcmp(p, kCheckpointMagic, sizeof(kCheckpointMagic)) != 0) return {};
    p += sizeof(kCheckpointMagic);
    if (memcmp(p, mi.info_hash, sizeof(mi.info_hash)) != 0) return {};
    p += sizeof(mi.info_hash);
    const uint32_t pieces = p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24);
    if (pieces != mi.num_pieces) return {};
    return std::vector<uint8_t>(p + 4, data.data() + data.size());
}

// Through a temporary, so a cut write never leaves half a bitfield under the
// real name. Without a checkpoint the engine hashes what is on the card.
bool saveCheckpoint(const std::string& path, const metainfo_t& mi,
                    const std::vector<uint8_t>& bitfield) {
    const uint32_t n = mi.num_pieces;
    std::vector<uint8_t> data(kCheckpointMagic, kCheckpointMagic + sizeof(kCheckpointMagic));
    data.insert(data.end(), mi.info_hash, mi.info_hash + sizeof(mi.info_hash));
    for (int shift = 0; shift < 32; shift += 8) data.push_back(static_cast<uint8_t>(n >> shift));
    data.insert(data.end(), bitfield.begin(), bitfield.end());
    if (!writeFile(path + ".tmp", data.data(), data.size())) return false;
    std::error_code ec;
    fs::remove(emu::fromUtf8(path), ec);  // the SD card's rename does not replace
    fs::rename(emu::fromUtf8(path + ".tmp"), emu::fromUtf8(path), ec);
    return !ec;
}

// Parses and checks what the engine and the card can take. `mi` needs
// metainfo_free only when `parsed` comes back true.
// `direct`: its peers are known without a tracker (x.pe of a magnet link).
TorrentRefusal parse(const std::vector<uint8_t>& data, metainfo_t& mi, bool& parsed, bool direct = false) {
    parsed = !data.empty() && metainfo_parse(data.data(), data.size(), &mi);
    if (!parsed) return TorrentRefusal::NotTorrent;
    if (mi.num_trackers == 0 && !direct) return TorrentRefusal::NoTracker;
    if (TorrentService::inflightPieces(mi.piece_length) == 0) return TorrentRefusal::PiecesTooLarge;
    if (mi.num_files == 0) return TorrentRefusal::NotTorrent;
    if (mi.num_files > TorrentService::kMaxFiles) return TorrentRefusal::TooManyFiles;
    // The name is one file or one folder: nothing above it.
    if (strchr(mi.name, '/')) return TorrentRefusal::NotTorrent;
    return TorrentRefusal::None;
}

const char* stateName(TorrentState state) {
    switch (state) {
    case TorrentState::Paused:
        return "paused";
    case TorrentState::Failed:
        return "failed";
    case TorrentState::Done:
        return "done";
    case TorrentState::FetchingInfo:
        return "fetching";
    case TorrentState::Choosing:
        return "choosing";
    default:
        return "queued";  // what was downloading waits its turn again
    }
}

// What malloc can still give: the heap is taken whole at start. On a PC,
// EQX_FREE_RAM (in MB) makes it up, as for the download sheet; 0 without it.
uint64_t freeMemory() {
#if defined(PLATFORM_SWITCH)
    return static_cast<uint64_t>(fake_heap_end - fake_heap_start) - mallinfo().uordblks;
#else
    const char* made = std::getenv("EQX_FREE_RAM");
    return made ? std::strtoull(made, nullptr, 10) * 1000 * 1000 : 0;
#endif
}

bool appletMode() {
#if defined(PLATFORM_SWITCH)
    const AppletType at = appletGetAppletType();
    return at != AppletType_Application && at != AppletType_SystemApplication;
#else
    return false;
#endif
}

// The engine's peer cap, said in the log.
uint32_t peerCapNow() {
    const bool applet = appletMode();
    const uint64_t spare = freeMemory();
    const uint32_t cap = TorrentService::peerCap(applet, spare);
    brls::Logger::info("TorrentService: {} peers at most ({}, {} MiB free)", cap,
                       applet ? "applet" : "application", spare >> 20);
    return cap;
}

// Equinox: the console woke from sleep. The applet hook only counts the
// wakes; the worker resets the network of the engine it ticks next.
std::atomic<unsigned> g_resumes{0};
#if defined(PLATFORM_SWITCH)
AppletHookCookie g_resumeHook;
bool g_resumeHooked = false;

void onApplet(AppletHookType hook, void*) {
    if (hook == AppletHookType_OnResume) g_resumes.fetch_add(1);
}
#endif

// Once for each wake `seen` has not seen.
void resetOnResume(torrent_t* engine, unsigned& seen) {
    const unsigned resumes = g_resumes.load();
    if (resumes == seen) return;
    seen = resumes;
    torrent_network_reset(engine);
}

bool isId(const std::string& id) {
    return id.size() == 40 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// A stream's engine, on its thread: a verified piece's package bytes go to
// the installer; a piece is asked for once the installer has room for it.
int putToStream(void* user, uint32_t file, int64_t offset, const uint8_t* data, size_t size) {
    return static_cast<pkg::StreamBuffer*>(user)->put(file, static_cast<uint64_t>(offset), data, size) ? 1 : 0;
}

}  // namespace

void TorrentSpeedHistory::advance(Clock::time_point now, uint32_t bps) {
    if (!started_) {
        started_ = true;
        last_ = now;
        return;
    }
    if (now < last_) return;
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now - last_).count();
    last_ += std::chrono::seconds(seconds);
    for (seconds = std::min<decltype(seconds)>(seconds, kSeconds); seconds > 0; seconds--) {
        ring_[next_] = bps;
        next_ = (next_ + 1) % kSeconds;
    }
}

TorrentSpeedHistory::Samples TorrentSpeedHistory::samples() const {
    Samples out;
    for (size_t i = 0; i < kSeconds; i++) out[i] = ring_[(next_ + i) % kSeconds];
    return out;
}

struct TorrentService::Task {
    // Guarded by the service mutex.
    TorrentStatus status;
    bool cancelled = false;
    TorrentSpeedHistory speeds;
    bool live = false;  // its engine is open: the worker writes the speeds

    // Set when it is made, then constant. The engine borrows `mi` and `partDir`.
    metainfo_t mi{};
    bool parsed = false;
    std::string destDir;
    std::string finalPath;       // <destDir>/<name>
    std::string partDir;         // <finalPath>.part: the engine's folder
    std::string checkpointPath;  // inside partDir
    std::vector<uint32_t> files;  // the chosen ones, ascending; empty: all
    std::vector<storage_file_config_t> configs;  // one per file
    uint32_t leftOutPieces = 0;  // pieces with no byte of a chosen file
    uint64_t leftOutBytes = 0;   // theirs
    // Installs as it downloads (TorrentStatus::stream): the files that are
    // packages, in install order. Their configs are SINK.
    bool stream = false;
    std::vector<uint32_t> packages;
    // It came as a magnet link: kept to ask again, and for its x.pe peers.
    // Without `parsed`, the file list has not come yet and `mi` is empty.
    std::string magnet;
    std::vector<std::array<uint8_t, 6>> peers;  // compact, dialed without a tracker
    bool ask = false;  // its files are chosen by the user even when it has one
    bool metaTried = false;  // its torrent was looked for among the kept ones

    // Worker thread only.
    torrent_t* engine = nullptr;
    bool uploading = false;  // what the engine was told of live seeding
    uint64_t uploaded = 0;   // by its engines closed this session
    // Its seed's engine (TorrentService::seed_): set and cleared with the
    // service lock held, so clear() can wait for it to close. `seedOpening`:
    // the worker opens it, without the lock.
    torrent_t* seeder = nullptr;
    bool seedOpening = false;
    // Guarded by the service mutex. Its files could not be shared (gone, or
    // none read): not picked again until seeding is turned on again.
    bool seedRefused = false;
    // A stream's: shared with its install. `opened`: the buffer's starts() the
    // engine opened at. `complete`: every piece came; the install goes on.
    std::shared_ptr<pkg::StreamBuffer> buffer;
    uint32_t opened = 0;
    bool complete = false;
    // Of each piece, where its first package byte still to come is in the
    // installer's order, and how many there are: {UINT64_MAX, 0} for none.
    std::vector<std::pair<uint64_t, uint64_t>> spans;
    uint32_t checkpointPieces = 0;
    Clock::time_point nextCheckpoint{};
    Clock::time_point nextEvent{};
    Clock::time_point nextDirect{};

    ~Task() {
        if (parsed) metainfo_free(&mi);
    }

    // A magnet link, before its file list is known.
    static std::shared_ptr<Task> makeMagnet(const std::string& link, const std::string& destDir,
                                            const std::string& name, TorrentRefusal& refusal) {
        auto parsedLink = std::make_unique<magnet_t>();
        if (!magnet_parse(link.c_str(), parsedLink.get())) {
            refusal = TorrentRefusal::BadMagnet;
            return nullptr;
        }
        if (parsedLink->num_trackers == 0 && parsedLink->num_peers == 0) {
            refusal = TorrentRefusal::NoPeerSource;
            return nullptr;
        }
        refusal = TorrentRefusal::None;
        auto task = std::make_shared<Task>();
        task->magnet = link;
        task->destDir = destDir;
        task->setPeers(*parsedLink);
        char id[41];
        hex20(id, parsedLink->info_hash);
        task->status.id = id;
        task->status.name = !name.empty() ? name : parsedLink->name[0] ? parsedLink->name : id;
        task->status.state = TorrentState::FetchingInfo;
        return task;
    }

    void setPeers(const magnet_t& link) {
        peers.clear();
        for (uint32_t i = 0; i < link.num_peers; i++) {
            std::array<uint8_t, 6> peer;
            memcpy(peer.data(), link.peers + i * 6, 6);
            peers.push_back(peer);
        }
    }

    static std::shared_ptr<Task> make(const std::vector<uint8_t>& data, const std::string& destDir,
                                      std::vector<uint32_t> files, TorrentRefusal& refusal,
                                      bool direct = false, bool stream = false) {
        auto task = std::make_shared<Task>();
        metainfo_t& mi = task->mi;
        refusal = parse(data, mi, task->parsed, direct);
        if (refusal != TorrentRefusal::None) return nullptr;

        std::sort(files.begin(), files.end());
        files.erase(std::unique(files.begin(), files.end()), files.end());
        if (files.size() == mi.num_files) files.clear();
        if (!files.empty() && files.back() >= mi.num_files) {
            refusal = TorrentRefusal::NoFiles;
            return nullptr;
        }

        // Which files reach the card, and which pieces carry none of them.
        task->configs.assign(mi.num_files, storage_file_config_t{});
        uint64_t chosenBytes = 0;
        int64_t needed = 0, last = -1;  // pieces needed; the last one counted
        uint64_t neededBytes = 0;
        for (uint32_t i = 0; i < mi.num_files; i++) {
            const bool chosen =
                files.empty() || std::binary_search(files.begin(), files.end(), i);
            task->configs[i].mode = chosen ? STORAGE_FILE_DISK : STORAGE_FILE_SKIP;
            const mi_file_t& file = mi.files[i];
            if (!chosen || file.length <= 0) continue;
            chosenBytes += static_cast<uint64_t>(file.length);
            const int64_t from = std::max(file.offset / mi.piece_length, last + 1);
            const int64_t to = (file.offset + file.length - 1) / mi.piece_length;
            if (to >= from) {
                needed += to - from + 1;
                neededBytes += static_cast<uint64_t>(std::min(mi.total_length, (to + 1) * mi.piece_length) -
                                                     from * mi.piece_length);
            }
            last = std::max(last, to);
        }
        if (chosenBytes == 0) {
            refusal = TorrentRefusal::NoFiles;
            return nullptr;
        }
        task->files = std::move(files);
        task->leftOutPieces = mi.num_pieces - static_cast<uint32_t>(needed);
        task->leftOutBytes = static_cast<uint64_t>(mi.total_length) - neededBytes;
        if (stream) {
            // The chosen packages: what goes to the installer, base game first.
            std::vector<std::string> paths;
            for (uint32_t i = 0; i < mi.num_files; i++)
                if (task->configs[i].mode == STORAGE_FILE_DISK && mi.files[i].length > 0 &&
                    InstallService::installable(mi.files[i].path))
                    paths.push_back(mi.files[i].path);
            InstallService::order(paths);
            for (const std::string& path : paths)
                for (uint32_t i = 0; i < mi.num_files; i++)
                    if (task->configs[i].mode == STORAGE_FILE_DISK && path == mi.files[i].path) {
                        task->configs[i].mode = STORAGE_FILE_SINK;
                        task->packages.push_back(i);
                        break;
                    }
            task->stream = !task->packages.empty();
        }

        task->destDir = destDir;
        task->finalPath = destDir + "/" + mi.name;
        task->partDir = task->finalPath + kPartSuffix;
        task->checkpointPath = task->partDir + "/" + kCheckpointFile;

        char id[41];
        hex20(id, mi.info_hash);
        TorrentStatus& status = task->status;
        status.id = id;
        status.name = mi.name;
        status.bytesTotal = chosenBytes;
        status.piecesTotal = static_cast<uint32_t>(needed);
        status.filesTotal = mi.num_files;
        status.filesChosen =
            task->files.empty() ? mi.num_files : static_cast<uint32_t>(task->files.size());
        status.dest = task->finalPath;
        status.stream = task->stream;
        return task;
    }
};

std::string TorrentService::torrentsFolder() { return std::string(emu::kDataRoot) + "/torrents"; }
std::string TorrentService::downloadsFolder() { return torrentsFolder() + "/downloads"; }
std::string TorrentService::stateFolder() { return torrentsFolder() + "/state"; }

TorrentService& TorrentService::instance() {
    static TorrentService service;
    return service;
}

void TorrentService::start(const std::string& stateDir) {
    curl_global_init(CURL_GLOBAL_ALL);
    setLogPath(stateDir);
    log_set_sink(logLine);
    // The DHT's known nodes, for a warm start: with the app's other data.
    static const std::string dhtCache = std::string(emu::kDataRoot) + "/dht.cache";
    dht_engine_set_cache_path(dhtCache.c_str());
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
#if defined(PLATFORM_SWITCH)
    equinox_log_socket_config();
    if (!g_resumeHooked) {
        appletHook(&g_resumeHook, onApplet, nullptr);
        g_resumeHooked = true;
    }
#endif
    stateDir_ = stateDir;
    load();
    started_ = true;
    quitting_ = false;
    thread_ = std::thread(&TorrentService::worker, this);
}

void TorrentService::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) return;
        quitting_ = true;
        wake_.notify_all();
    }
    thread_.join();
    // Every torrent and fetch is gone with the worker: the DHT's thread and
    // socket go too, its idle grace with them. The worker left it held (it
    // holds it to quit); the release lets a later start() use it again, and
    // with no session attached it starts nothing.
    if (dht_engine_shutdown()) dht_engine_hold(0);
#if defined(PLATFORM_SWITCH)
    if (g_resumeHooked) {
        appletUnhook(&g_resumeHook);
        g_resumeHooked = false;
    }
#endif
    flushLog(true);
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    tasks_.clear();
    prefetchList_.clear();
    prefetched_.clear();
}

void TorrentService::suspend(std::function<void()> stopped) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool alreadyStopped = !started_ || (suspended_ > 0 && stoppedWaiters_.empty());
        suspended_++;
        if (!alreadyStopped) {
            stoppedWaiters_.push_back(std::move(stopped));
            wake_.notify_all();
            return;
        }
    }
    if (stopped) stopped();
}

void TorrentService::resumeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (suspended_ > 0) suspended_--;
    wake_.notify_all();
}

bool TorrentService::suspended() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return suspended_ > 0;
}

void TorrentService::setLiveSeeding(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    // Turned on again: each finished torrent gets one more try.
    if (on && !liveSeeding_)
        for (const std::shared_ptr<Task>& task : tasks_) task->seedRefused = false;
    liveSeeding_ = on;
    wake_.notify_all();
}

void TorrentService::setListenPort(uint16_t port) { listenPort_ = port; }

void TorrentService::setSeedCacheLimit(uint64_t bytes) { seedCacheLimit_ = bytes; }

TorrentRefusal TorrentService::inspect(const std::string& torrentPath, TorrentInfo& info) {
    const std::vector<uint8_t> data = readFile(torrentPath, kMaxTorrentFileSize);
    metainfo_t mi{};
    bool parsed = false;
    const TorrentRefusal refusal = parse(data, mi, parsed);
    if (refusal == TorrentRefusal::None) {
        char id[41];
        hex20(id, mi.info_hash);
        info = TorrentInfo{};
        info.id = id;
        info.name = mi.name;
        info.size = static_cast<uint64_t>(mi.total_length);
        for (uint32_t i = 0; i < mi.num_files; i++)
            info.files.push_back(
                {mi.files[i].path, static_cast<uint64_t>(std::max<int64_t>(mi.files[i].length, 0))});
    }
    if (parsed) {
        info.pieceLength = static_cast<uint64_t>(mi.piece_length);
        metainfo_free(&mi);
    }
    return refusal;
}

TorrentRefusal TorrentService::submitTorrentFile(const std::string& torrentPath,
                                                 const std::string& destDir,
                                                 const std::vector<uint32_t>& files,
                                                 TorrentInstall install, bool stream) {
    const std::vector<uint8_t> data = readFile(torrentPath, kMaxTorrentFileSize);
    TorrentRefusal refusal = TorrentRefusal::None;
    const std::shared_ptr<Task> task = Task::make(data, destDir, files, refusal, false, stream);
    if (!task) {
        brls::Logger::warning("TorrentService: {} refused ({})", torrentPath,
                              static_cast<int>(refusal));
        return refusal;
    }
    task->status.install = install;
    std::error_code ec;
    if (fs::exists(emu::fromUtf8(task->finalPath), ec)) return TorrentRefusal::Exists;

    std::string stateDir;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const TorrentRefusal taken = refusalFor(*task);
        if (taken != TorrentRefusal::None) return taken;
        stateDir = stateDir_;
    }
    // The queue's own copy: the user may delete the .torrent they added, and
    // without it the entry would be gone after a restart.
    fs::create_directories(emu::fromUtf8(stateDir), ec);
    if (!writeFile(stateDir + "/" + task->status.id + ".torrent", data.data(), data.size())) {
        brls::Logger::warning("TorrentService: could not keep a copy of {}", torrentPath);
        return TorrentRefusal::NotSaved;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const TorrentRefusal taken = refusalFor(*task);
    if (taken != TorrentRefusal::None) return taken;
    // A finished one whose file is gone is downloaded again.
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(),
                                [&task](const auto& other) {
                                    return other->status.id == task->status.id;
                                }),
                 tasks_.end());
    tasks_.push_back(task);
    dirty_ = true;
    post(TorrentEvent{task->status});
    wake_.notify_all();
    return TorrentRefusal::None;
}

// The torrent a magnet link is turned into, once a peer has sent its info
// dictionary. One at a time; it owns everything its thread touches.
struct TorrentService::FetchJob {
    std::string id;
    std::unique_ptr<magnet_t> link = std::make_unique<magnet_t>();
    uint32_t timeoutMs = 0;
    std::atomic<bool> cancel{false};
    std::thread thread;
    // The thread's until `done`.
    metadata_result_t result = METADATA_CANCELLED;
    std::vector<uint8_t> torrent;
    // Guarded by the service mutex.
    bool done = false;
    bool cancelling = false;
    Clock::time_point giveUpAt{};
    bool prefetch = false;  // asked by prefetch(), not by the queue
    bool whole = false;     // with the whole time: the sheet's game, or a Download's
    uint32_t slots = 0;     // peers asked at once
    Clock::time_point began{};
    metadata_stats_t stats{};  // the thread's until `done`
    // A prefetch's time, from `began`, changed while it runs (retimeFetch);
    // past it, the fetch stops as if it had run out.
    std::atomic<Clock::rep> deadline{0};
    std::atomic<bool> expired{false};
    void setTime(uint32_t ms) { deadline = (began + std::chrono::milliseconds(ms)).time_since_epoch().count(); }
};

std::string TorrentService::magnetId(const std::string& magnet) {
    auto link = std::make_unique<magnet_t>();
    if (!magnet_parse(magnet.c_str(), link.get())) return {};
    char id[41];
    hex20(id, link->info_hash);
    return id;
}

void TorrentService::prefetch(std::vector<PrefetchItem> items) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto listed = [](const std::vector<PrefetchItem>& list, const std::string& id) {
        return std::any_of(list.begin(), list.end(), [&id](const PrefetchItem& item) { return item.id == id; });
    };
    // Off the list is forgotten, but the fetch running: coming back, a game is
    // looked for on the card again, and asked again when it had failed.
    const std::string running = fetch_ && fetch_->prefetch && !fetch_->cancelling ? fetch_->id : std::string();
    for (auto it = prefetched_.begin(); it != prefetched_.end();) {
        if (it->first != running && !listed(items, it->first)) {
            it = prefetched_.erase(it);
            prefetchVersion_++;
        } else {
            ++it;
        }
    }
    for (const PrefetchItem& item : items) {
        const auto [found, made] = prefetched_.try_emplace(item.id);
        Prefetched& one = found->second;
        if (made) prefetchVersion_++;
        // Left over from the fetch that ran past its list: looked at again.
        if (!made && one.state != PrefetchState::Busy && !listed(prefetchList_, item.id)) {
            one = Prefetched{};
            prefetchVersion_++;
        }
        // The sheet's, failed in the time of the page: again with the whole time.
        if (one.state == PrefetchState::Failed && item.sheet && !one.triedWhole) {
            one.state = PrefetchState::Busy;
            prefetchVersion_++;
        }
    }
    prefetchList_ = std::move(items);
    prefetchStopped_ = false;
    retimeFetch();
    wake_.notify_all();
}

void TorrentService::stopPrefetch() {
    std::lock_guard<std::mutex> lock(mutex_);
    prefetchList_.clear();
    prefetched_.clear();
    prefetchStopped_ = true;
    prefetchVersion_++;
    wake_.notify_all();
}

std::map<std::string, TorrentService::PrefetchState> TorrentService::prefetchStates() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::map<std::string, PrefetchState> states;
    for (const auto& [id, one] : prefetched_) states.emplace(id, one.state);
    return states;
}

void TorrentService::setPrefetched(const std::string& id, PrefetchState state) {
    const auto found = prefetched_.find(id);
    if (found == prefetched_.end() || found->second.state == state) return;
    found->second.state = state;
    prefetchVersion_++;
}

void TorrentService::setSwarms(std::function<void(const std::string&, int32_t, int32_t, int32_t)> swarms) {
    std::lock_guard<std::mutex> lock(mutex_);
    swarms_ = std::move(swarms);
}

void TorrentService::setNotes(std::function<void(const std::string&)> note) {
    std::lock_guard<std::mutex> lock(mutex_);
    notes_ = std::move(note);
}

void TorrentService::note(const std::string& line) const {
    if (notes_) notes_(line);
}

void TorrentService::debugMetadataTimeout(uint32_t ms, uint32_t pageMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    metadataTimeoutMs_ = ms ? ms : kMetadataTimeoutMs;
    prefetchTimeoutMs_ = pageMs ? pageMs : kPrefetchTimeoutMs;
}

TorrentRefusal TorrentService::submitMagnet(const std::string& magnet, const std::string& destDir,
                                            const std::string& name, bool ask) {
    TorrentRefusal refusal = TorrentRefusal::None;
    const std::shared_ptr<Task> task = Task::makeMagnet(magnet, destDir, name, refusal);
    if (!task) return refusal;
    task->ask = ask;
    std::lock_guard<std::mutex> lock(mutex_);
    // Its name is not known yet: only the torrent itself can be in the way.
    // A finished one stays: what it downloaded is on the card.
    for (const std::shared_ptr<Task>& other : tasks_) {
        if (other->status.id != task->status.id || other->cancelled) continue;
        return other->status.state == TorrentState::Done ? TorrentRefusal::Exists : TorrentRefusal::Queued;
    }
    tasks_.push_back(task);
    dirty_ = true;
    post(TorrentEvent{task->status});
    wake_.notify_all();
    return TorrentRefusal::None;
}

bool TorrentService::pendingFiles(const std::string& id, TorrentInfo& info) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task || task->cancelled || task->status.state != TorrentState::Choosing) return false;
    const metainfo_t& mi = task->mi;
    info = TorrentInfo{};
    info.id = id;
    info.name = mi.name;
    info.size = static_cast<uint64_t>(mi.total_length);
    for (uint32_t i = 0; i < mi.num_files; i++)
        info.files.push_back(
            {mi.files[i].path, static_cast<uint64_t>(std::max<int64_t>(mi.files[i].length, 0))});
    return true;
}

TorrentRefusal TorrentService::chooseFiles(const std::string& id, const std::vector<uint32_t>& files, bool stream) {
    std::string copy, destDir, magnet;
    bool direct = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::shared_ptr<Task> task = find(id);
        if (!task || task->cancelled || task->status.state != TorrentState::Choosing)
            return TorrentRefusal::NotTorrent;
        copy = stateDir_ + "/" + id + ".torrent";
        destDir = task->destDir;
        direct = !task->peers.empty();
    }
    TorrentRefusal refusal = TorrentRefusal::None;
    const std::shared_ptr<Task> chosen =
        Task::make(readFile(copy, kMaxTorrentFileSize), destDir, files, refusal, direct, stream);
    if (!chosen) return refusal;

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = std::find_if(tasks_.begin(), tasks_.end(),
                                 [&id](const auto& task) { return task->status.id == id && !task->cancelled; });
    if (it == tasks_.end() || (*it)->status.state != TorrentState::Choosing)
        return TorrentRefusal::NotTorrent;
    chosen->magnet = (*it)->magnet;
    chosen->peers = (*it)->peers;
    chosen->status.install = (*it)->status.install;
    *it = chosen;
    dirty_ = true;
    post(TorrentEvent{chosen->status});
    wake_.notify_all();
    return TorrentRefusal::None;
}

// Two entries never share a torrent or a place on the card: the .part folder
// and the final name are both made from the torrent's name.
TorrentRefusal TorrentService::refusalFor(const Task& task) const {
    for (const std::shared_ptr<Task>& other : tasks_) {
        const bool same = other->status.id == task.status.id;
        if (same && other->status.state == TorrentState::Done) continue;
        if (same) return TorrentRefusal::Queued;
        if (!other->finalPath.empty() && other->finalPath == task.finalPath &&
            other->status.state != TorrentState::Done)
            return TorrentRefusal::NameTaken;
    }
    return TorrentRefusal::None;
}

std::shared_ptr<TorrentService::Task> TorrentService::find(const std::string& id) const {
    // One that was cancelled stays until the worker takes it out, and the
    // same link may be asked for again before that.
    for (const std::shared_ptr<Task>& task : tasks_)
        if (task->status.id == id && !task->cancelled) return task;
    return nullptr;
}

void TorrentService::pause(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task || !(running(task->status.state) || task->status.state == TorrentState::FetchingInfo)) return;
    task->status.state = TorrentState::Paused;
    task->status.pause = TorrentPause::User;
    task->status.downBps = 0;
    task->status.uploadBps = 0;
    task->status.seedCacheBytes = 0;
    task->status.peers = 0;
    dirty_ = true;
    post(TorrentEvent{task->status});
    wake_.notify_all();
}

void TorrentService::setInstall(const std::string& id, TorrentInstall install) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task || task->status.install == install) return;
    task->status.install = install;
    dirty_ = true;
    post(TorrentEvent{task->status});
    wake_.notify_all();
}

void TorrentService::resume(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task) return;
    TorrentStatus& status = task->status;
    if (status.state != TorrentState::Paused && status.state != TorrentState::Failed) return;
    // A magnet link without its file list asks for it again.
    status.state = task->parsed ? TorrentState::Queued : TorrentState::FetchingInfo;
    status.pause = TorrentPause::None;
    status.error.clear();
    status.why = TorrentRefusal::None;
    status.pieceLength = 0;
    dirty_ = true;
    post(TorrentEvent{status});
    wake_.notify_all();
}

void TorrentService::cancel(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task) return;
    task->cancelled = true;
    wake_.notify_all();
}

void TorrentService::clear(const std::string& id) {
    std::string copy;
    bool stream = false;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto it = std::find_if(tasks_.begin(), tasks_.end(), [&id](const auto& task) {
            return task->status.id == id && task->status.state == TorrentState::Done;
        });
        if (it == tasks_.end()) return;
        const std::shared_ptr<Task> task = *it;
        stream = task->stream;
        tasks_.erase(it);
        // Another torrent of the same files would open them again while the
        // caller deletes them: it is not picked to seed until seeding is
        // turned on again.
        for (const std::shared_ptr<Task>& other : tasks_)
            if (other->finalPath == task->finalPath) other->seedRefused = true;
        dirty_ = true;
        copy = stateDir_ + "/" + id + ".torrent";
        post(TorrentEvent{task->status, true});
        wake_.notify_all();
        // Its seed has its files open: the worker closes it at once.
        if (!seedClosed_.wait_for(lock, std::chrono::seconds(3),
                                  [&task] { return !task->seeder && !task->seedOpening; }))
            brls::Logger::warning("TorrentService: the seed of {} did not close in 3 s", id);
    }
    std::error_code ec;
    fs::remove(emu::fromUtf8(copy), ec);
    // Its install, kept listed while the download was not over, goes with it.
    InstallStatus install;
    if (stream && InstallService::instance().find(id, install) && install.streamed)
        InstallService::instance().remove(id);
}

void TorrentService::pauseAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::shared_ptr<Task>& task : tasks_) {
        if (!running(task->status.state) && task->status.state != TorrentState::FetchingInfo) continue;
        task->status.state = TorrentState::Paused;
        task->status.pause = TorrentPause::User;
        task->status.downBps = 0;
        task->status.uploadBps = 0;
        task->status.seedCacheBytes = 0;
        task->status.peers = 0;
        dirty_ = true;
        post(TorrentEvent{task->status});
    }
    wake_.notify_all();
}

void TorrentService::resumePaused() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::shared_ptr<Task>& task : tasks_) {
        if (task->status.state != TorrentState::Paused) continue;
        task->status.state = task->parsed ? TorrentState::Queued : TorrentState::FetchingInfo;
        task->status.pause = TorrentPause::None;
        task->status.error.clear();
        dirty_ = true;
        post(TorrentEvent{task->status});
    }
    wake_.notify_all();
}

std::vector<TorrentStatus> TorrentService::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TorrentStatus> all;
    for (const std::shared_ptr<Task>& task : tasks_)
        if (!task->cancelled) all.push_back(task->status);
    return all;
}

std::vector<TorrentFile> TorrentService::finishedFiles(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    std::vector<TorrentFile> files;
    if (!task || task->status.state != TorrentState::Done) return files;
    const metainfo_t& mi = task->mi;
    for (uint32_t i = 0; i < mi.num_files; i++) {
        if (!task->files.empty() && !std::binary_search(task->files.begin(), task->files.end(), i))
            continue;
        // Installed as it came: not on the card.
        if (std::find(task->packages.begin(), task->packages.end(), i) != task->packages.end()) continue;
        files.push_back({mi.is_multi ? task->finalPath + "/" + mi.files[i].path : task->finalPath,
                         static_cast<uint64_t>(std::max<int64_t>(mi.files[i].length, 0))});
    }
    return files;
}

TorrentSpeedHistory::Samples TorrentService::speedHistory(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task) return {};
    if (!task->live) task->speeds.advance(Clock::now(), 0);
    return task->speeds.samples();
}

int TorrentService::subscribe(std::function<void(const TorrentEvent&)> listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int token = nextToken_++;
    listeners_[token] = std::move(listener);
    return token;
}

void TorrentService::unsubscribe(int token) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_.erase(token);
}

// Runs on the UI thread. Each listener is looked up right before its call, so
// one that unsubscribed meanwhile is skipped.
void TorrentService::post(TorrentEvent event) {
    brls::sync([this, event = std::move(event)] {
        std::vector<int> tokens;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& entry : listeners_) tokens.push_back(entry.first);
        }
        for (int token : tokens) {
            std::function<void(const TorrentEvent&)> listener;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = listeners_.find(token);
                if (it == listeners_.end()) continue;
                listener = it->second;
            }
            listener(event);
        }
    });
}

// MARK: - The saved queue
//
// <stateDir>/queue.json, next to one <id>.torrent per entry:
//   {"version": 1, "torrents": [{"id", "dest", "state": queued | paused |
//    failed | done, "pause": user | disk, "error", "done": bytes,
//    "files": [chosen indices], absent for all,
//    "magnet": the link it came from, "name": shown before its file list,
//    "ask": true while a link waits for its list and for the user's choice,
//    "why": a TorrentRefusal for a failed link, "piece": its piece length when that is why,
//    "install": a TorrentInstall, when the place was said with the download,
//    "stream": true when its packages install as they come}]}
// state is also fetching (a magnet link without its file list: it has no
// .torrent copy yet) and choosing.
// An entry that cannot be understood, or whose .torrent copy is gone, is
// skipped. A damaged file falls back to queue.json.old, then to an empty queue.

void TorrentService::load() {
    tasks_.clear();
    json_t* root = nullptr;
    for (const char* suffix : {"", ".old"}) {
        const std::vector<uint8_t> text =
            readFile(stateDir_ + "/" + kQueueFile + suffix, kMaxTorrentFileSize);
        if (text.empty()) continue;
        json_error_t error;
        root = json_loadb(reinterpret_cast<const char*>(text.data()), text.size(), 0, &error);
        if (json_is_array(json_object_get(root, "torrents"))) break;
        brls::Logger::warning("TorrentService: {}{} is damaged", kQueueFile, suffix);
        json_decref(root);
        root = nullptr;
    }
    if (!root) return;

    size_t index;
    json_t* entry;
    json_array_foreach(json_object_get(root, "torrents"), index, entry) {
        const auto text = [entry](const char* key) {
            const json_t* value = json_object_get(entry, key);
            return json_is_string(value) ? std::string(json_string_value(value)) : std::string();
        };
        const std::string id = text("id"), dest = text("dest"), state = text("state");
        const std::string magnet = text("magnet");
        const bool ask = json_is_true(json_object_get(entry, "ask"));
        const bool stream = json_is_true(json_object_get(entry, "stream"));
        if (!isId(id) || dest.empty() || find(id)) continue;
        std::vector<uint32_t> files;
        size_t at;
        json_t* file;
        json_array_foreach(json_object_get(entry, "files"), at, file) {
            if (json_is_integer(file) && json_integer_value(file) >= 0)
                files.push_back(static_cast<uint32_t>(json_integer_value(file)));
        }
        TorrentRefusal refusal = TorrentRefusal::None;
        std::shared_ptr<Task> linked;
        if (!magnet.empty()) linked = Task::makeMagnet(magnet, dest, text("name"), refusal);
        if (linked && linked->status.id != id) linked.reset();
        std::shared_ptr<Task> task =
            Task::make(readFile(stateDir_ + "/" + id + ".torrent", kMaxTorrentFileSize), dest, files,
                       refusal, linked && !linked->peers.empty(), stream);
        if (task && task->status.id != id) task.reset();
        if (task && linked) {
            task->magnet = magnet;
            task->peers = linked->peers;
            // The list came and the choice did not: closed in between.
            if (state == "choosing" || (state == "fetching" && (task->mi.num_files > 1 || ask)))
                task->status.state = TorrentState::Choosing;
        } else if (!task) {
            task = linked;  // its file list is still to come
            if (task) task->ask = ask;
        }
        if (!task) {
            brls::Logger::warning("TorrentService: dropped {} from the saved queue", id);
            continue;
        }
        TorrentStatus& status = task->status;
        const json_t* install = json_object_get(entry, "install");
        if (json_is_integer(install) && json_integer_value(install) >= 0 &&
            json_integer_value(install) <= static_cast<json_int_t>(TorrentInstall::Internal))
            status.install = static_cast<TorrentInstall>(json_integer_value(install));
        const json_t* why = json_object_get(entry, "why");
        if (state == "failed" && json_is_integer(why) && json_integer_value(why) > 0 &&
            json_integer_value(why) <= static_cast<json_int_t>(TorrentRefusal::NoMetadata))
            status.why = static_cast<TorrentRefusal>(json_integer_value(why));
        const json_t* piece = json_object_get(entry, "piece");
        if (status.why == TorrentRefusal::PiecesTooLarge && json_is_integer(piece) && json_integer_value(piece) > 0)
            status.pieceLength = static_cast<uint64_t>(json_integer_value(piece));
        if (state == "paused") {
            status.state = TorrentState::Paused;
            status.pause = text("pause") == "disk" ? TorrentPause::DiskFull : TorrentPause::User;
        } else if (state == "failed") {
            status.state = TorrentState::Failed;
        } else if (state == "done") {
            status.state = TorrentState::Done;
        }
        if (status.state == TorrentState::Failed || status.pause == TorrentPause::DiskFull)
            status.error = text("error");
        const json_t* done = json_object_get(entry, "done");
        if (json_is_integer(done))
            status.bytesDone = std::min<uint64_t>(
                static_cast<uint64_t>(std::max<json_int_t>(json_integer_value(done), 0)),
                status.bytesTotal);
        if (status.state == TorrentState::Done) {
            status.bytesDone = status.bytesTotal;
            status.piecesDone = status.piecesTotal;
        }
        tasks_.push_back(task);
    }
    json_decref(root);
}

void TorrentService::save(std::unique_lock<std::mutex>& lock) {
    dirty_ = false;
    nextSave_ = Clock::now() + kSaveEvery;
    json_t* list = json_array();
    for (const std::shared_ptr<Task>& task : tasks_) {
        if (task->cancelled) continue;
        const TorrentStatus& status = task->status;
        json_t* entry = json_object();
        json_object_set_new(entry, "id", json_string(status.id.c_str()));
        json_object_set_new(entry, "dest", json_string(task->destDir.c_str()));
        json_object_set_new(entry, "state", json_string(stateName(status.state)));
        if (status.state == TorrentState::Paused)
            json_object_set_new(
                entry, "pause",
                json_string(status.pause == TorrentPause::DiskFull ? "disk" : "user"));
        if (!status.error.empty())
            json_object_set_new(entry, "error", json_string(status.error.c_str()));
        if (!task->magnet.empty()) {
            json_object_set_new(entry, "magnet", json_string(task->magnet.c_str()));
            if (!task->parsed) json_object_set_new(entry, "name", json_string(status.name.c_str()));
            if (task->ask && !task->parsed) json_object_set_new(entry, "ask", json_true());
        }
        if (status.install != TorrentInstall::Unset)
            json_object_set_new(entry, "install", json_integer(static_cast<json_int_t>(status.install)));
        if (task->stream) json_object_set_new(entry, "stream", json_true());
        if (status.state == TorrentState::Failed && status.why != TorrentRefusal::None)
            json_object_set_new(entry, "why", json_integer(static_cast<json_int_t>(status.why)));
        if (status.state == TorrentState::Failed && status.pieceLength > 0)
            json_object_set_new(entry, "piece", json_integer(static_cast<json_int_t>(status.pieceLength)));
        json_object_set_new(entry, "done", json_integer(static_cast<json_int_t>(status.bytesDone)));
        if (!task->files.empty()) {
            json_t* files = json_array();
            for (uint32_t file : task->files) json_array_append_new(files, json_integer(file));
            json_object_set_new(entry, "files", files);
        }
        json_array_append_new(list, entry);
    }
    json_t* root = json_object();
    json_object_set_new(root, "version", json_integer(1));
    json_object_set_new(root, "torrents", list);
    char* text = json_dumps(root, JSON_INDENT(1));
    json_decref(root);
    const std::string file = stateDir_ + "/" + kQueueFile;

    lock.unlock();
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(stateDir_), ec);
    const bool saved = text && writeFile(file + ".tmp", text, strlen(text)) &&
                       emu::replaceKeepingBackup(emu::fromUtf8(file + ".tmp"), emu::fromUtf8(file),
                                                 emu::fromUtf8(file + ".old"));
    free(text);
    if (!saved) brls::Logger::warning("TorrentService: could not save {}", file);
    lock.lock();
}

// MARK: - The engine

bool TorrentService::openEngine(Task& task, std::string& error) {
    torrent_reap_announces(0);
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(task.partDir), ec);
    if (!fs::is_directory(emu::fromUtf8(task.partDir), ec)) {
        error = "cannot create the folder " + task.partDir;
        return false;
    }

    // A new download has nothing to hash: an empty bitfield skips the scan.
    // Something on the card without its checkpoint is hashed from the start.
    std::vector<uint8_t> bitfield;
    if (!fs::exists(emu::fromUtf8(task.partDir + "/" + task.mi.name), ec))
        bitfield.assign(bitfieldSize(task.mi), 0);
    else
        bitfield = loadCheckpoint(task.checkpointPath, task.mi);

    torrent_options_t options{};
    std::vector<uint32_t> order;
    if (task.stream) {
        // From where the installer reads: what it holds from an engine before
        // is asked for again, the packages it installed are left out, and so
        // is what it read of the one it is in. Pieces go in its order.
        pkg::StreamBuffer& buffer = *task.buffer;
        const pkg::StreamBuffer::Start start = buffer.reopen();
        const size_t current = start.package;
        const uint64_t position = start.position;
        const metainfo_t& mi = task.mi;
        const int64_t length = mi.piece_length;
        task.spans.assign(mi.num_pieces, {UINT64_MAX, 0});
        std::vector<bool> listed(mi.num_pieces, false);
        for (size_t k = 0; k < task.packages.size(); k++) {
            const uint32_t f = task.packages[k];
            storage_file_config_t& config = task.configs[f];
            config.mode = k < current ? STORAGE_FILE_SKIP : STORAGE_FILE_SINK;
            config.sink = putToStream;
            config.user = &buffer;
            config.ready_bytes = k == current ? position : 0;
            if (k < current) continue;
            const mi_file_t& file = mi.files[f];
            const int64_t from = file.offset + static_cast<int64_t>(config.ready_bytes);
            const int64_t end = file.offset + file.length;
            for (int64_t piece = from / length; from < end && piece <= (end - 1) / length; piece++) {
                const int64_t lo = std::max(piece * length, from), hi = std::min((piece + 1) * length, end);
                const uint64_t at = buffer.at(f, static_cast<uint64_t>(lo - file.offset));
                std::pair<uint64_t, uint64_t>& span = task.spans[piece];
                span.first = std::min(span.first, at);
                span.second += static_cast<uint64_t>(hi - lo);
                if (!listed[piece]) order.push_back(static_cast<uint32_t>(piece));
                listed[piece] = true;
            }
        }
        for (uint32_t piece = 0; piece < mi.num_pieces; piece++)
            if (!listed[piece]) order.push_back(piece);
        options.strict_piece_order = 1;
        options.piece_order = order.data();
        options.piece_order_count = static_cast<uint32_t>(order.size());
        options.request_allowed = [](void* user, uint32_t piece) -> int {
            const Task& task = *static_cast<const Task*>(user);
            const std::pair<uint64_t, uint64_t>& span = task.spans[piece];
            return span.first == UINT64_MAX || task.buffer->wants(span.first, span.first + span.second);
        };
        options.request_allowed_user = &task;
        task.opened = start.starts;
    }
    options.files = task.configs.data();
    options.max_inflight_pieces =
        task.stream ? streamInflightPieces(task.mi.piece_length) : inflightPieces(task.mi.piece_length);
    options.request_pipeline_limit = kRequestPipeline;
    options.have_bitfield = bitfield.empty() ? nullptr : bitfield.data();
    options.have_bitfield_len = static_cast<uint32_t>(bitfield.size());
    options.max_peers = peerCapNow();
    task.engine = torrent_create_ex(&task.mi, listenPort_, task.partDir.c_str(), &options);
    if (!task.engine) {
        error = storage_open_error();
        if (error.empty()) error = "out of memory";
        return false;
    }
    task.uploading = liveSeeding_;
    torrent_set_upload_enabled(task.engine, task.uploading);
    applySeedCache(task);
    task.checkpointPieces = 0;
    task.nextCheckpoint = Clock::now() + kCheckpointEvery;
    task.nextDirect = Clock::time_point{};
    return true;
}

// MARK: - Magnet links

// Starts, ends and gives up on the fetch of a magnet link's file list.
bool TorrentService::stepFetch(std::unique_lock<std::mutex>& lock) {
    const bool allowed = !quitting_ && suspended_ == 0;
    const auto wants = [this](const std::shared_ptr<Task>& task) {
        return task && !task->cancelled && !task->parsed &&
               task->status.state == TorrentState::FetchingInfo;
    };
    // A prefetch goes on, also past its page, until it is stopped or a link of
    // the queue waits for another file list.
    const auto prefetchGoesOn = [&](const FetchJob& job) {
        if (!job.prefetch || job.cancelling || prefetchStopped_) return false;
        return std::none_of(tasks_.begin(), tasks_.end(), [&](const std::shared_ptr<Task>& task) {
            return wants(task) && task->status.id != job.id;
        });
    };
    if (fetch_) {
        if (fetch_->done) {
            const std::shared_ptr<FetchJob> job = std::move(fetch_);
            fetch_.reset();
            const std::string stateDir = stateDir_;
            const auto swarms = swarms_;
            lock.unlock();
            job->thread.join();
            // Past its time (retimeFetch): it ran out, it was not cancelled.
            if (job->result == METADATA_CANCELLED && job->expired && !job->cancel)
                job->result = job->stats.peers_found ? METADATA_NO_ANSWER : METADATA_NO_PEERS;
            const bool saved = job->result == METADATA_OK && saveMeta(stateDir, job->id, job->torrent);
            const tracker_scrape_t& swarm = job->stats.swarm;
            if (swarm.answered && swarms) {
                // The list came: never "no peers", whoever sent it.
                uint32_t peers = job->stats.tracker_peers;
                if (job->result == METADATA_OK) peers = std::max({peers, job->stats.peers_connected, 1u});
                swarms(job->id, swarm.found ? swarm.seeders : -1, swarm.found ? swarm.leechers : -1,
                       static_cast<int32_t>(std::min<uint32_t>(peers, INT32_MAX)));
            }
            lock.lock();
            metaTrimDue_ = metaTrimDue_ || saved;
            if (const auto found = prefetched_.find(job->id);
                found != prefetched_.end() && job->result != METADATA_CANCELLED) {
                if (job->whole) found->second.triedWhole = true;
                // The sheet's game, asked with the time of the page: again with the whole time.
                const bool again = std::any_of(prefetchList_.begin(), prefetchList_.end(), [&](const PrefetchItem& item) {
                    return item.id == job->id && item.sheet && !found->second.triedWhole;
                });
                if (job->result == METADATA_OK)
                    setPrefetched(job->id, PrefetchState::Ready);
                else if (!again)
                    setPrefetched(job->id, PrefetchState::Failed);
            }
            if (job->prefetch) {
                const long long ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - job->began).count();
                const std::string head = "prefetch " + job->id.substr(0, 8) + ": ";
                if (swarm.found)
                    note(head + "the trackers say " + std::to_string(swarm.seeders) + " seeding, " +
                         std::to_string(swarm.leechers) + " downloading");
                if (job->result == METADATA_OK)
                    note(head + "file list from peers in " + std::to_string(ms) + " ms");
                else if (job->result != METADATA_CANCELLED)
                    note(head + "no file list after " + std::to_string(ms) + " ms (" +
                         (job->result == METADATA_NO_PEERS ? "no peers" : "no answer") + ")");
            }
            const metadata_stats_t& stats = job->stats;
            note("metadata " + job->id.substr(0, 8) + ": " + std::to_string(job->slots) + " at once, " +
                 std::to_string(stats.peers_tried) + " of " + std::to_string(stats.peers_found) + " peers tried (" +
                 std::to_string(stats.tracker_peers) + " from trackers, " + std::to_string(stats.dht_peers) +
                 " from dht), " +
                 std::to_string(stats.peers_connected) + " connected, " + std::to_string(stats.peers_ut_metadata) +
                 " with ut_metadata, first block " +
                 (stats.first_block_ms ? std::to_string(stats.first_block_ms) + " ms" : std::string("none")) +
                 ", " + std::to_string(stats.took_ms) + " ms in all");
            // A prefetch without the list does not fail a Download that took it
            // over late: that one asks the peers with its own time.
            if (!quitting_ && suspended_ == 0 && job->result != METADATA_CANCELLED &&
                (!job->prefetch || job->result == METADATA_OK))
                fetched(lock, *job);
            return true;
        }
        retimeFetch();
        if (allowed && (wants(find(fetch_->id)) || prefetchGoesOn(*fetch_))) return false;
        const Clock::time_point now = Clock::now();
        if (!fetch_->cancelling) {
            if (fetch_->prefetch) note("prefetch " + fetch_->id.substr(0, 8) + ": cancelled");
            fetch_->cancel = true;
            fetch_->cancelling = true;
            fetch_->giveUpAt = now + kFetchStopWait;
        } else if (now >= fetch_->giveUpAt) {
            // Inside the resolver, deaf to the cancel: it ends on its own data
            // and shutdown joins it.
            zombies_.push_back(std::move(fetch_));
            fetch_.reset();
            return true;
        }
        return false;
    }
    if (!allowed) return false;
    for (const std::shared_ptr<Task>& task : tasks_) {
        if (!wants(task)) continue;
        if (!task->metaTried) {
            // Kept from an earlier fetch: no peer is asked.
            task->metaTried = true;
            const std::string id = task->status.id, stateDir = stateDir_;
            lock.unlock();
            FetchJob kept;
            kept.id = id;
            kept.torrent = loadMeta(stateDir, id);
            lock.lock();
            if (!kept.torrent.empty()) {
                kept.result = METADATA_OK;
                fetched(lock, kept);
            }
            return true;
        }
        auto job = std::make_shared<FetchJob>();
        job->id = task->status.id;
        job->timeoutMs = metadataTimeoutMs_;
        if (!magnet_parse(task->magnet.c_str(), job->link.get())) continue;
        startFetch(job);
        return true;
    }
    return stepPrefetch(lock);
}

// The prefetch, in the order of its list: the card and the catalog's info
// dictionary of every game first, then the peers, one game at a time.
bool TorrentService::stepPrefetch(std::unique_lock<std::mutex>& lock) {
    const auto busy = [this](const PrefetchItem& item, bool looked) {
        const auto found = prefetched_.find(item.id);
        return found != prefetched_.end() && found->second.state == PrefetchState::Busy &&
               found->second.looked == looked;
    };
    // A download's engine gets its step between two of these.
    const bool downloading = std::any_of(tasks_.begin(), tasks_.end(),
                                         [](const std::shared_ptr<Task>& task) { return running(task->status.state); });
    const std::string stateDir = stateDir_;
    auto next = std::find_if(prefetchList_.begin(), prefetchList_.end(),
                             [&](const PrefetchItem& item) { return busy(item, false); });
    if (next != prefetchList_.end()) {
        const PrefetchItem item = *next;
        lock.unlock();
        const bool kept = !loadMeta(stateDir, item.id).empty();
        bool read = false, fromCatalog = false;
        std::string magnet;
        if (!kept && item.details) {
            std::vector<uint8_t> info;
            read = item.details(magnet, info);
            if (read && !info.empty()) {
                static const char kHead[] = "d4:info", kTail[] = "e";
                std::vector<uint8_t> torrent(kHead, kHead + sizeof kHead - 1);
                torrent.insert(torrent.end(), info.begin(), info.end());
                torrent.insert(torrent.end(), kTail, kTail + sizeof kTail - 1);
                fromCatalog = saveMeta(stateDir, item.id, torrent);
            }
        }
        lock.lock();
        metaTrimDue_ = metaTrimDue_ || fromCatalog;
        const auto found = prefetched_.find(item.id);
        if (found == prefetched_.end() || found->second.state != PrefetchState::Busy) return !downloading;  // forgotten meanwhile
        found->second.looked = true;
        const std::string head = "prefetch " + item.id.substr(0, 8) + ": ";
        if (kept || fromCatalog) {
            note(head + (kept ? "file list already on the card" : "file list from the catalog's info_dict"));
            setPrefetched(item.id, PrefetchState::Ready);
        } else if (!read || magnetId(magnet) != item.id) {
            note(head + "no magnet link of its own in the catalog");
            found->second.triedWhole = true;
            setPrefetched(item.id, PrefetchState::Failed);
        } else {
            found->second.magnet = magnet;
        }
        return !downloading;
    }
    if (metaTrimDue_) {
        metaTrimDue_ = false;
        const std::vector<std::string> keep = prefetchIds();
        lock.unlock();
        trimMeta(stateDir, keep);
        lock.lock();
        return !downloading;
    }
    next = std::find_if(prefetchList_.begin(), prefetchList_.end(),
                        [&](const PrefetchItem& item) { return busy(item, true); });
    if (next == prefetchList_.end()) return false;
    const PrefetchItem& item = *next;
    auto job = std::make_shared<FetchJob>();
    job->id = item.id;
    job->whole = item.sheet;
    job->timeoutMs = metadataTimeoutMs_;  // the most it may get; its own time is its deadline
    job->prefetch = true;
    job->began = Clock::now();
    job->setTime(item.sheet ? metadataTimeoutMs_ : std::min(prefetchTimeoutMs_, metadataTimeoutMs_));
    Prefetched& one = prefetched_[item.id];
    if (!magnet_parse(one.magnet.c_str(), job->link.get())) {
        setPrefetched(item.id, PrefetchState::Failed);
        return true;
    }
    note("prefetch " + item.id.substr(0, 8) + ": asking the peers" + (item.sheet ? " (the sheet's)" : ""));
    startFetch(job);
    return true;
}

// The sheet opened on the game being asked, or a Download of it: the whole
// time, counted from when it began; the sheet closed: the time of the page.
// Never cancelled for it: what the peers already said is not lost.
void TorrentService::retimeFetch() {
    // Already past its time: it ends as it is, and the sheet asks again with the whole time.
    if (!fetch_ || !fetch_->prefetch || fetch_->cancelling || fetch_->done || fetch_->expired) return;
    FetchJob& job = *fetch_;
    const bool sheet = std::any_of(prefetchList_.begin(), prefetchList_.end(),
                                   [&](const PrefetchItem& item) { return item.id == job.id && item.sheet; });
    const std::shared_ptr<Task> task = find(job.id);
    const bool download = task && !task->cancelled && !task->parsed && task->status.state == TorrentState::FetchingInfo;
    if (sheet || download) {
        if (job.whole) return;
        job.whole = true;
        job.setTime(metadataTimeoutMs_);
        note("prefetch " + job.id.substr(0, 8) + ": " +
             (download ? "taken over by the download, with the whole time" : "promoted to the sheet's, with the whole time"));
    } else if (job.whole) {
        job.whole = false;
        job.setTime(std::min(prefetchTimeoutMs_, metadataTimeoutMs_));
        note("prefetch " + job.id.substr(0, 8) + ": back to the time of the page");
    }
}

std::vector<std::string> TorrentService::prefetchIds() const {
    std::vector<std::string> ids;
    for (const PrefetchItem& item : prefetchList_) ids.push_back(item.id);
    return ids;
}

void TorrentService::startFetch(const std::shared_ptr<FetchJob>& job) {
    fetch_ = job;
    // Decided once, when it starts: a Download that starts later shares the
    // network with at most these.
    job->slots = std::any_of(tasks_.begin(), tasks_.end(),
                             [](const std::shared_ptr<Task>& task) { return running(task->status.state); })
                     ? kFetchSlotsDownloading
                     : kFetchSlots;
    job->thread = std::thread([this, job] {
        uint8_t peerId[20];
        memcpy(peerId, TORRENT_PEER_ID_PREFIX, 8);
        for (int i = 8; i < 20; i++) peerId[i] = static_cast<uint8_t>('a' + rand() % 26);
        uint8_t* out = nullptr;
        size_t size = 0;
        const metadata_result_t result = metadata_fetch(
            job->link.get(), peerId, job->timeoutMs, job->slots,
            [](void* user) -> int {
                FetchJob& fetching = *static_cast<FetchJob*>(user);
                if (fetching.cancel.load()) return 1;
                const Clock::rep deadline = fetching.deadline.load();
                if (deadline == 0 || Clock::now().time_since_epoch().count() < deadline) return 0;
                fetching.expired = true;
                return 1;
            },
            job.get(),
            &out, &size, &job->stats);
        if (out) job->torrent.assign(out, out + size);
        free(out);
        std::lock_guard<std::mutex> guard(mutex_);
        job->result = result;
        job->done = true;
        wake_.notify_all();
    });
}

// The file list came, or did not. The entry becomes a torrent like the ones
// added from a file, in the same place of the queue.
void TorrentService::fetched(std::unique_lock<std::mutex>& lock, FetchJob& job) {
    const auto entry = [this, &job] {
        return std::find_if(tasks_.begin(), tasks_.end(),
                            [&job](const auto& task) { return task->status.id == job.id && !task->cancelled; });
    };
    auto it = entry();
    if (it == tasks_.end()) return;
    const std::shared_ptr<Task> old = *it;
    if (old->cancelled || old->parsed || old->status.state != TorrentState::FetchingInfo) return;

    TorrentRefusal why = TorrentRefusal::None;
    std::shared_ptr<Task> made;
    if (job.result == METADATA_OK) {
        made = Task::make(job.torrent, old->destDir, {}, why, !old->peers.empty());
        if (made && made->status.id != old->status.id) {
            made.reset();
            why = TorrentRefusal::NotTorrent;
        }
        // Said with the reason, so the torrent can be made again with smaller ones.
        metainfo_t mi{};
        if (why == TorrentRefusal::PiecesTooLarge &&
            metainfo_parse(job.torrent.data(), job.torrent.size(), &mi)) {
            old->status.pieceLength = static_cast<uint64_t>(mi.piece_length);
            metainfo_free(&mi);
        }
    } else {
        why = job.result == METADATA_NO_PEERS ? TorrentRefusal::NoPeers : TorrentRefusal::NoMetadata;
    }
    if (made) {
        for (const std::shared_ptr<Task>& other : tasks_)
            if (other != old && !other->cancelled && !other->finalPath.empty() &&
                other->finalPath == made->finalPath && other->status.state != TorrentState::Done)
                why = TorrentRefusal::NameTaken;
        const std::string copy = stateDir_ + "/" + job.id + ".torrent", stateDir = stateDir_;
        lock.unlock();
        std::error_code ec;
        if (why == TorrentRefusal::None && fs::exists(emu::fromUtf8(made->finalPath), ec))
            why = TorrentRefusal::Exists;
        if (why == TorrentRefusal::None) {
            fs::create_directories(emu::fromUtf8(stateDir), ec);
            if (!writeFile(copy, job.torrent.data(), job.torrent.size())) why = TorrentRefusal::NotSaved;
        }
        lock.lock();
        it = entry();
        if (it == tasks_.end() || *it != old || old->cancelled ||
            old->status.state != TorrentState::FetchingInfo)
            return;
    }
    dirty_ = true;
    if (why != TorrentRefusal::None) {
        old->status.state = TorrentState::Failed;
        old->status.why = why;
        brls::Logger::error("TorrentService: magnet {}: refused ({})", job.id, static_cast<int>(why));
        post(TorrentEvent{old->status});
        return;
    }
    made->magnet = old->magnet;
    made->peers = old->peers;
    made->status.install = old->status.install;
    made->status.state = made->mi.num_files > 1 || old->ask ? TorrentState::Choosing : TorrentState::Queued;
    *it = made;
    post(TorrentEvent{made->status});
}

// Leaves no socket or open file of the engine behind, and no thread but an
// announce still waiting for its tracker (see torrent_destroy).
void TorrentService::closeEngine(Task& task, bool checkpoint) {
    if (!task.engine) return;
    torrent_stat_t stat{};
    torrent_stat(task.engine, &stat);
    task.uploaded += stat.uploaded;
    if (checkpoint) {
        std::vector<uint8_t> bitfield(bitfieldSize(task.mi));
        // 0 while the engine still hashes what is on the card: nothing to save.
        if (torrent_copy_have_bitfield(task.engine, bitfield.data(),
                                       static_cast<uint32_t>(bitfield.size())) &&
            !saveCheckpoint(task.checkpointPath, task.mi, bitfield))
            brls::Logger::warning("TorrentService: could not save {}", task.checkpointPath);
    }
    torrent_destroy(task.engine);
    task.engine = nullptr;
}

bool TorrentService::openSeeder(std::unique_lock<std::mutex>& lock) {
    const std::shared_ptr<Task> seed = seed_;
    seed->seedOpening = true;
    lock.unlock();
    const Task& task = *seed;
    torrent_t* engine = nullptr;
    // The chosen files on the card: not the packages of a stream, which
    // went to the installer.
    std::vector<storage_file_config_t> configs(task.mi.num_files);
    bool any = false;
    for (uint32_t i = 0; i < task.mi.num_files; i++) {
        const bool chosen = task.files.empty() || std::binary_search(task.files.begin(), task.files.end(), i);
        const bool package = std::find(task.packages.begin(), task.packages.end(), i) != task.packages.end();
        const bool disk = chosen && !package && task.mi.files[i].length > 0;
        configs[i].mode = disk ? STORAGE_FILE_DISK : STORAGE_FILE_SKIP;
        configs[i].read_only = disk;
        any = any || disk;
    }
    std::error_code ec;
    if (any && fs::exists(emu::fromUtf8(task.finalPath), ec)) {
        // Every piece of those files was verified: none is hashed again.
        const std::vector<uint8_t> all(bitfieldSize(task.mi), 0xff);
        torrent_options_t options{};
        options.files = configs.data();
        options.have_bitfield = all.data();
        options.have_bitfield_len = static_cast<uint32_t>(all.size());
        options.max_inflight_pieces = 1;
        options.max_peers = peerCapNow();
        engine = torrent_create_ex(&task.mi, listenPort_, task.destDir.c_str(), &options);
        if (engine) {
            torrent_enter_upload_only(engine);
            brls::Logger::info("TorrentService: {} seeds", task.status.name);
        }
    }
    lock.lock();
    seed->seedOpening = false;
    seed->seeder = engine;
    if (!engine) seedClosed_.notify_all();
    return engine != nullptr;
}

// Its packages never reach the card: what it uploads of them is kept in RAM.
void TorrentService::applySeedCache(Task& task) {
    if (!task.stream || !task.uploading) return;
    torrent_set_seed_cache_limit(task.engine, seedCacheBytes(appletMode(), freeMemory(),
                                                             static_cast<uint64_t>(task.mi.piece_length),
                                                             seedCacheLimit_));
}

void TorrentService::closeSeeder(std::unique_lock<std::mutex>& lock) {
    const std::shared_ptr<Task> seed = seed_;
    torrent_t* engine = seed->seeder;
    lock.unlock();
    torrent_stat_t stat{};
    torrent_stat(engine, &stat);
    torrent_destroy(engine);
    lock.lock();
    seed->seeder = nullptr;
    seed->uploaded += stat.uploaded;
    TorrentStatus& status = seed->status;
    status.seeding = false;
    status.uploadBps = 0;
    status.peers = 0;
    status.uploadedBytes = static_cast<int64_t>(seed->uploaded);
    if (std::find(tasks_.begin(), tasks_.end(), seed) != tasks_.end()) post(TorrentEvent{status});
    seedClosed_.notify_all();
}

// Every piece is verified: the file, or the torrent's folder, leaves the
// .part folder under its own name.
bool TorrentService::finish(Task& task, std::string& error) {
    closeEngine(task, false);
    const fs::path part = emu::fromUtf8(task.partDir);
    std::error_code ec;
    // Where the engine puts a file whose own path the card refused.
    if (fs::exists(part / "_files", ec)) {
        error = "a path in this torrent is too long for the card";
        return false;
    }
    // Only packages, all installed: nothing to keep.
    if (task.stream && !fs::exists(part / emu::fromUtf8(task.mi.name), ec)) {
        fs::remove_all(part, ec);
        return true;
    }
    fs::rename(part / emu::fromUtf8(task.mi.name), emu::fromUtf8(task.finalPath), ec);
    if (ec) {
        error = "rename: " + ec.message();
        return false;
    }
    fs::remove_all(part, ec);
    return true;
}

TorrentService::StreamStep TorrentService::stepStream(Task& task, std::string& error) {
    InstallService& installs = InstallService::instance();
    const std::string& id = task.status.id;
    InstallStatus install;
    const bool known = installs.find(id, install) && install.streamed;
    // Also when the app closed or it paused between its last package and the
    // last piece: the engine opens again for what is not a package. A Done one
    // of an earlier download of it goes when this one submits.
    if (known && install.state == InstallState::Done && (task.buffer || task.status.bytesDone > 0)) {
        if (task.complete) {
            task.buffer.reset();
            return StreamStep::Finish;
        }
        if (!task.buffer) {
            std::vector<pkg::StreamBuffer::Package> packages;
            for (uint32_t file : task.packages)
                packages.push_back({file, static_cast<uint64_t>(task.mi.files[file].length)});
            task.buffer = std::make_shared<pkg::StreamBuffer>(std::move(packages), 0);
            task.buffer->begin(task.packages.size(), 0);  // all installed
        }
        return StreamStep::Open;
    }
    if (task.buffer && !task.buffer->error().empty()) {
        error = task.buffer->error();
        task.buffer.reset();
        task.complete = false;
        // Taken out of the installs: out of the queue too.
        if (error == "cancelled") {
            task.cancelled = true;
            wake_.notify_all();
            return StreamStep::Wait;
        }
        return StreamStep::Fail;
    }
    if (!task.buffer) {
        std::vector<pkg::StreamBuffer::Package> packages;
        std::vector<std::string> paths;
        std::vector<uint64_t> sizes;
        for (uint32_t file : task.packages) {
            const uint64_t size = static_cast<uint64_t>(task.mi.files[file].length);
            packages.push_back({file, size});
            paths.push_back("torrent:" + id + "/" + task.mi.files[file].path);
            sizes.push_back(size);
        }
        auto buffer = std::make_shared<pkg::StreamBuffer>(std::move(packages),
                                                          static_cast<uint64_t>(streamHeldBytes(task.mi.piece_length)));
        const InstallTarget target =
            task.status.install == TorrentInstall::Internal ? InstallTarget::Internal : InstallTarget::SdCard;
        if (!installs.submitStream(id, task.status.name, std::move(paths), std::move(sizes), target, buffer)) {
            error = "another install of it is not over";
            return StreamStep::Fail;
        }
        task.buffer = std::move(buffer);
        task.complete = false;
    }
    if (!task.buffer->begun()) return StreamStep::Wait;
    if (task.complete && task.buffer->starts() == task.opened) return StreamStep::Wait;  // it installs the rest
    task.complete = false;
    return StreamStep::Open;
}

void TorrentService::worker() {
    std::unique_lock<std::mutex> lock(mutex_);
    std::shared_ptr<Task> task;  // the one whose engine is open
    bool dhtHeld = false;
    unsigned seedResumes = g_resumes.load(), taskResumes = seedResumes;
    for (;;) {
        const bool allowed = !quitting_ && suspended_ == 0;
        // The DHT is shared and outlives a torrent by its idle grace: while
        // suspended (a stream, a runner) or quitting it stops, here and not
        // on the UI thread (it joins its thread and saves its nodes), before
        // the waiters below are told the network is quiet.
        if (allowed == dhtHeld) {
            dhtHeld = !allowed;
            lock.unlock();
            dht_engine_hold(dhtHeld ? 1 : 0);
            lock.lock();
            continue;
        }
        if (task && !(allowed && !task->cancelled && running(task->status.state))) {
            const bool checkpoint = !task->cancelled;
            lock.unlock();
            closeEngine(*task, checkpoint);
            lock.lock();
            if (!task->cancelled && running(task->status.state)) {
                task->status.state = TorrentState::Queued;
                task->status.downBps = 0;
                task->status.uploadBps = 0;
                task->status.seedCacheBytes = 0;
                task->status.peers = 0;
                post(TorrentEvent{task->status});
            }
            dirty_ = true;  // how far it got
            task->live = false;
            task.reset();
            continue;
        }
        // A seed ends when a download is to run, when seeding was turned
        // off, or when it left the queue; a suspend only closes its engine.
        if (seed_) {
            const bool wanted =
                liveSeeding_ && !quitting_ && !seed_->cancelled && seed_->status.state == TorrentState::Done &&
                std::find(tasks_.begin(), tasks_.end(), seed_) != tasks_.end() &&
                std::none_of(tasks_.begin(), tasks_.end(),
                             [](const std::shared_ptr<Task>& other) { return running(other->status.state); });
            if (seed_->seeder && !(wanted && allowed)) {
                closeSeeder(lock);
                continue;
            }
            if (!wanted) seed_.reset();
        }
        if (stepFetch(lock)) continue;
        if (quitting_) break;
        // A stream paused or failed: its installer parks instead of holding
        // the install worker; it goes on when the download does.
        for (const std::shared_ptr<Task>& other : tasks_)
            if (other->buffer) other->buffer->park(!running(other->status.state));

        if (allowed) {
            const auto gone = std::find_if(tasks_.begin(), tasks_.end(),
                                           [](const auto& other) { return other->cancelled; });
            if (gone != tasks_.end()) {
                const std::shared_ptr<Task> cancelled = *gone;
                tasks_.erase(gone);
                dirty_ = true;
                const std::string copy = stateDir_ + "/" + cancelled->status.id + ".torrent";
                // Added again before it went (the sheet opened again from the kept
                // torrent): its copy is the new one's now. Its part folder goes
                // unless a torrent of the same name already downloads into it; the
                // new one starts from nothing, with only the files it chose.
                const bool again = std::any_of(tasks_.begin(), tasks_.end(), [&cancelled](const auto& other) {
                    return other->status.id == cancelled->status.id;
                });
                const bool inUse = std::any_of(tasks_.begin(), tasks_.end(), [&cancelled](const auto& other) {
                    return other->engine && other->partDir == cancelled->partDir;
                });
                lock.unlock();
                // What it installed of the package it was in is undone too; a
                // Done one only leaves the list.
                InstallStatus install;
                if (cancelled->stream && InstallService::instance().find(cancelled->status.id, install) &&
                    install.streamed)
                    InstallService::instance().remove(cancelled->status.id);
                std::error_code ec;
                // A magnet link without its file list has downloaded nothing.
                if (!inUse && !cancelled->partDir.empty()) fs::remove_all(emu::fromUtf8(cancelled->partDir), ec);
                if (!again) fs::remove(emu::fromUtf8(copy), ec);
                lock.lock();
                post(TorrentEvent{cancelled->status, true});
                continue;
            }
        }

        // The one downloading goes on; otherwise the first that may run.
        std::shared_ptr<Task> current = task;
        if (!current && allowed) {
            for (const std::shared_ptr<Task>& other : tasks_) {
                if (!running(other->status.state)) continue;
                current = other;
                break;
            }
        }
        if (!current) {
            // Stopped means the fetch of a magnet link too: it gets
            // kFetchStopWait, then goes on without anyone waiting.
            if (!stoppedWaiters_.empty() && !fetch_) {
                brls::sync([waiters = std::move(stoppedWaiters_)] {
                    for (const auto& stopped : waiters)
                        if (stopped) stopped();
                });
                stoppedWaiters_.clear();
            }
            if (dirty_) {
                save(lock);
                continue;
            }
            // None seeds: the Done one added last does (the list keeps the order
            // they were added in), also after seeding was turned off and on
            // again, or when it came back from the saved queue.
            if (!seed_ && allowed && liveSeeding_ && !fetch_) {
                for (auto it = tasks_.rbegin(); it != tasks_.rend(); ++it) {
                    const Task& other = **it;
                    if (other.status.state != TorrentState::Done || !other.parsed || other.cancelled ||
                        other.seedRefused)
                        continue;
                    seed_ = *it;
                    break;
                }
            }
            if (seed_ && allowed) {
                const std::shared_ptr<Task> seed = seed_;
                if (!seed->seeder) {
                    seedResumes = g_resumes.load();  // a wake before the open is not its
                    if (!openSeeder(lock)) {
                        seed->seedRefused = true;
                        seed_.reset();
                        continue;
                    }
                    // Cleared while it opened: closed on the next round.
                    if (std::find(tasks_.begin(), tasks_.end(), seed) == tasks_.end()) continue;
                    seed->status.seeding = true;
                    post(TorrentEvent{seed->status});
                }
                torrent_t* engine = seed->seeder;
                lock.unlock();
                resetOnResume(engine, seedResumes);
                const int result = torrent_tick(engine);
                torrent_stat_t stat{};
                torrent_stat(engine, &stat);
                lock.lock();
                TorrentStatus& status = seed->status;
                status.uploadBps = static_cast<int64_t>(stat.upload_bps);
                status.uploadedBytes = static_cast<int64_t>(seed->uploaded + stat.uploaded);
                status.peers = stat.num_active_peers;
                // Nothing left to upload: the files went, or none can be read.
                if (result < 0 || stat.available_pieces == 0) {
                    seed->seedRefused = true;
                    closeSeeder(lock);
                    seed_.reset();
                    continue;
                }
                const Clock::time_point now = Clock::now();
                if (now >= seed->nextEvent) {
                    seed->nextEvent = now + kProgressEvery;
                    post(TorrentEvent{status});
                }
                continue;
            }
            if (fetch_ && fetch_->cancelling)
                wake_.wait_for(lock, std::chrono::milliseconds(100));
            else
                wake_.wait(lock);
            continue;
        }
        if (dirty_ && Clock::now() >= nextSave_) {
            save(lock);
            continue;
        }
        if (current->stream && !task) {
            std::string error;
            const StreamStep step = stepStream(*current, error);
            if (step == StreamStep::Wait) {
                wake_.wait_for(lock, std::chrono::milliseconds(100));
                continue;
            }
            if (step != StreamStep::Open) {
                bool finished = false;
                if (step == StreamStep::Finish) {
                    lock.unlock();
                    finished = finish(*current, error);
                    lock.lock();
                }
                TorrentStatus& status = current->status;
                status.state = finished ? TorrentState::Done : TorrentState::Failed;
                status.error = finished ? std::string() : error.empty() ? "failed" : error;
                status.downBps = 0;
                status.uploadBps = 0;
                status.seedCacheBytes = 0;
                status.peers = 0;
                if (finished) {
                    status.bytesDone = status.bytesTotal;
                    status.piecesDone = status.piecesTotal;
                    if (liveSeeding_) seed_ = current;
                } else {
                    brls::Logger::error("TorrentService: {}: {}", status.name, status.error);
                }
                current->live = false;
                dirty_ = true;
                post(TorrentEvent{status});
                continue;
            }
        }

        std::string error;
        bool failed = false, done = false, diskFull = false, parked = false;
        torrent_stat_t stat{};
        const bool upload = liveSeeding_;
        lock.unlock();
        if (!task) {
            // A wake before the open is not this engine's: its sockets are new.
            taskResumes = g_resumes.load();
            if (openEngine(*current, error))
                task = current;
            else
                failed = true;
        }
        bool checkpointed = false;
        if (task) {
            const Clock::time_point now = Clock::now();
            if (!task->peers.empty() && now >= task->nextDirect) {
                for (const std::array<uint8_t, 6>& peer : task->peers) {
                    uint32_t ip;
                    uint16_t port;
                    memcpy(&ip, peer.data(), 4);
                    memcpy(&port, peer.data() + 4, 2);
                    torrent_add_peer(task->engine, ip, port);
                }
                task->nextDirect = now + kDirectPeersEvery;
            }
            if (task->uploading != upload) {
                task->uploading = upload;
                torrent_set_upload_enabled(task->engine, upload);
                applySeedCache(*task);
            }
            const uint64_t tickAt = perf_on ? now_us() : 0;
            resetOnResume(task->engine, taskResumes);
            const int result = torrent_tick(task->engine);
            if (tickAt)
                perf_add(PERF_TORRENT_TICK, now_us() - tickAt, 0);
            torrent_stat(task->engine, &stat);
            // A stream's engine closes when its installer stopped, starts again
            // from elsewhere or failed, and when every piece came: what it does
            // next is the installer's (stepStream).
            const bool stream = task->stream;
            if (stream && (result == 0 || !task->buffer->error().empty() || !task->buffer->begun() ||
                           task->buffer->starts() != task->opened)) {
                task->complete = result == 0;
                closeEngine(*task, true);
                parked = true;
            } else if (result < 0) {
                error = torrent_last_error(task->engine);
                diskFull = torrent_disk_full(task->engine);
                closeEngine(*task, true);
                failed = true;
            } else if (result == 0) {
                done = true;
                failed = !finish(*task, error);
            } else if (now >= task->nextCheckpoint &&
                       stat.num_pieces_done != task->checkpointPieces) {
                std::vector<uint8_t> bitfield(bitfieldSize(task->mi));
                if (torrent_copy_have_bitfield(task->engine, bitfield.data(),
                                               static_cast<uint32_t>(bitfield.size())))
                    saveCheckpoint(task->checkpointPath, task->mi, bitfield);
                task->checkpointPieces = stat.num_pieces_done;
                task->nextCheckpoint = now + kCheckpointEvery;
                checkpointed = true;
            }
        }
        lock.lock();

        TorrentStatus& status = current->status;
        const TorrentState before = status.state;
        if (task) {
            const Clock::time_point now = Clock::now();
            if (!task->live) task->speeds.advance(now, 0);  // the wait before its turn
            task->live = true;
            task->speeds.advance(
                now, static_cast<uint32_t>(std::min<uint64_t>(stat.speed_bps, UINT32_MAX)));
            // The engine counts the pieces of left-out files as done; a stream's
            // also those of what is installed, which are done.
            const uint64_t leftOut = current->stream ? current->leftOutBytes : stat.skipped_bytes;
            status.bytesDone =
                std::min<uint64_t>(stat.completed_bytes - std::min(stat.completed_bytes, leftOut), status.bytesTotal);
            status.piecesDone = std::min(
                stat.num_pieces_done - std::min(stat.num_pieces_done, current->leftOutPieces),
                status.piecesTotal);
            status.downBps = stat.speed_bps;
            status.peers = stat.num_active_peers;
            status.uploadBps = static_cast<int64_t>(stat.upload_bps);
            status.uploadedBytes = static_cast<int64_t>(task->uploaded + stat.uploaded);
            status.seedCacheBytes = static_cast<int64_t>(stat.seed_cache_bytes);
            // A pause that arrived during the tick stays.
            if (running(status.state))
                status.state = stat.verifying ? TorrentState::Verifying : TorrentState::Running;
        }
        if (parked) {
            status.downBps = 0;
            status.uploadBps = 0;
            status.seedCacheBytes = 0;
            status.peers = 0;
            current->live = false;
            task.reset();
        }
        if (failed || done) {
            // A full card is the user's to fix: paused, and resume tries again.
            if (failed && diskFull) {
                status.state = TorrentState::Paused;
                status.pause = TorrentPause::DiskFull;
            } else {
                status.state = failed ? TorrentState::Failed : TorrentState::Done;
            }
            status.error = failed ? (error.empty() ? "failed" : error) : std::string();
            status.downBps = 0;
            status.uploadBps = 0;
            status.seedCacheBytes = 0;
            status.peers = 0;
            if (done && !failed) {
                status.bytesDone = status.bytesTotal;
                status.piecesDone = status.piecesTotal;
                if (liveSeeding_) seed_ = current;
            }
            if (failed)
                brls::Logger::error("TorrentService: {}: {}", status.name, status.error);
            current->live = false;
            task.reset();
        }
        if (status.state != before || checkpointed) dirty_ = true;
        const Clock::time_point now = Clock::now();
        if (status.state != before || now >= current->nextEvent) {
            current->nextEvent = now + kProgressEvery;
            post(TorrentEvent{status});
        }
    }
    if (fetch_) zombies_.push_back(std::move(fetch_));
    fetch_.reset();
    const std::vector<std::shared_ptr<FetchJob>> jobs = std::move(zombies_);
    zombies_.clear();
    save(lock);
    lock.unlock();
    for (const std::shared_ptr<FetchJob>& job : jobs) {
        job->cancel = true;
        job->thread.join();
    }
    // No thread may outlive the app: the next program needs its memory.
    torrent_reap_announces(1);
}
