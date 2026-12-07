//
//  torrent_service.hpp
//  Equinox
//
//  The torrent queue: any number of torrents, one downloading at a time, the
//  others waiting in the order they came. The engine is the one in
//  app/src/torrent/core: TCP peers (MSE or plain), trackers, peer exchange
//  and incoming connections. It uploads while it downloads, and a finished
//  torrent seeds until the next download or the exit. One worker thread owns
//  it. The queue is saved and comes back after a restart.
//  All methods are thread-safe; listeners and `stopped` callbacks run on the
//  UI thread.
//

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Queued: waits its turn, also while a suspend is in force. FetchingInfo: a
// magnet link whose file list is being asked of its peers. Choosing: the list
// came, with several files, and the user has not chosen yet.
enum class TorrentState { Queued, Verifying, Running, Paused, Failed, Done, FetchingInfo, Choosing };
// Why a Paused one is paused. DiskFull: resume tries again.
enum class TorrentPause { None, User, DiskFull };

// Where its packages install once it is downloaded, when that was said with
// the download.
enum class TorrentInstall { Unset, SdCard, Internal };

// Why a torrent was not taken, or why a magnet link failed.
enum class TorrentRefusal {
    None,
    NotTorrent,      // unreadable, too large or not a torrent
    NoTracker,       // peers are only found through trackers
    PiecesTooLarge,  // over kMaxPieceLength: their buffers do not fit kPieceMemory
    TooManyFiles,    // over kMaxFiles
    NoFiles,         // nothing chosen, or a file that is not in it
    Exists,          // <destDir>/<name> is there already
    Queued,          // already in the queue
    NameTaken,       // another torrent of the queue downloads to the same name
    NotSaved,        // the queue's copy of the .torrent could not be written
    BadMagnet,       // not a magnet link with a v1 info hash
    NoPeerSource,    // a magnet link with no tracker (tr) and no peer (x.pe)
    NoPeers,         // its trackers and peers gave nobody to ask, in time
    NoMetadata,      // there were peers; none sent the file list, in time
};

struct TorrentStatus {
    std::string id;  // the info hash in hex
    std::string name;
    TorrentState state = TorrentState::Queued;
    TorrentPause pause = TorrentPause::None;
    // Of the chosen files.
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    uint64_t downBps = 0;
    uint32_t peers = 0;  // connected and past the handshake
    uint32_t piecesDone = 0;
    uint32_t piecesTotal = 0;
    uint32_t filesChosen = 0;
    uint32_t filesTotal = 0;
    std::string dest;   // the file, or the folder of a torrent with several
    std::string error;  // Failed, and Paused by a full card
    // Failed for one of these reasons: said in the user's language, not `error`.
    TorrentRefusal why = TorrentRefusal::None;
    uint64_t pieceLength = 0;  // of a link refused as PiecesTooLarge: said with the reason
    TorrentInstall install = TorrentInstall::Unset;  // kept with the queue
    // Installs as it downloads: its packages go from the verified pieces to
    // the installer and never reach the card. The other chosen files do.
    bool stream = false;
    // Done, and uploading what it has on the card: until the next download,
    // a suspend or the exit. False while suspended.
    bool seeding = false;
    int64_t uploadBps = 0;      // 0 while suspended
    int64_t uploadedBytes = 0;  // this session, downloading and seeding
    int64_t seedCacheBytes = 0; // RAM kept to upload pieces that are not on the card
};

struct TorrentEvent {
    TorrentStatus status;
    bool removed = false;  // left the queue: cancelled, or a finished one cleared
};

struct TorrentFile {
    std::string path;  // inside the torrent's folder
    uint64_t size = 0;
};

// What a .torrent holds, before it is queued.
struct TorrentInfo {
    std::string id;
    std::string name;
    uint64_t size = 0;
    uint64_t pieceLength = 0;        // also of one refused as PiecesTooLarge
    std::vector<TorrentFile> files;  // one entry for a single-file torrent
};

// The download speed of the last two minutes, one sample a second. Fixed
// memory; not saved.
class TorrentSpeedHistory {
  public:
    static constexpr size_t kSeconds = 120;
    using Clock = std::chrono::steady_clock;
    using Samples = std::array<uint32_t, kSeconds>;  // bytes a second, oldest first

    // One sample of `bps` for each whole second since the last one.
    void advance(Clock::time_point now, uint32_t bps);
    // Seconds before the first advance read 0.
    Samples samples() const;

  private:
    Samples ring_{};
    size_t next_ = 0;  // the oldest sample: where the next one goes
    bool started_ = false;
    Clock::time_point last_{};
};

class TorrentService {
  public:
    // What bounds the engine's memory next to a stream. Peers connected at
    // once: kMaxPeers (MAX_PEERS in torrent/core/peer.h), ~100 KiB each;
    // kAppletPeers in applet mode when less than kPeerMemoryFloor is free
    // as the engine opens: that floor is what installing as it downloads
    // asks for (see download_sheet.cpp) plus the 96 peers.
    static constexpr uint32_t kMaxPeers = 96;
    static constexpr uint32_t kAppletPeers = 48;
    static constexpr uint64_t kPeerMemoryFloor = 160ull * 1024 * 1024;
    static constexpr uint32_t peerCap(bool applet, uint64_t freeBytes) {
        return applet && freeBytes < kPeerMemoryFloor ? kAppletPeers : kMaxPeers;
    }
    static constexpr uint16_t kDefaultListenPort = 51413;
    // Piece buffers alive at once, downloading or being hashed: no more than
    // this, and fewer when kPieceMemory does not hold as many.
    static constexpr uint32_t kMaxInflightPieces = 2;
    // Besides those the engine keeps two buffers of one piece: a recycled one
    // (PIECE_BUF_POOL_MAX) and the one it verifies what is on the card with.
    static constexpr uint32_t kSparePieceBuffers = 2;
    // What every buffer of one piece may take together.
    static constexpr int64_t kPieceMemory = 64 * 1024 * 1024;
    static constexpr int64_t kMaxPieceLength = 16 * 1024 * 1024;
    // The pieces in flight of a torrent with pieces of this length. 0: not
    // even one fits, and the torrent is refused.
    static constexpr uint32_t inflightPieces(int64_t pieceLength) {
        if (pieceLength <= 0 || pieceLength > kMaxPieceLength) return 0;
        const int64_t buffers = kPieceMemory / pieceLength;
        if (buffers <= kSparePieceBuffers) return 0;
        return buffers - kSparePieceBuffers < kMaxInflightPieces
                   ? static_cast<uint32_t>(buffers - kSparePieceBuffers)
                   : kMaxInflightPieces;
    }
    // Installing as it downloads, the piece buffers and the bytes held for the
    // installer share kPieceMemory: one piece fewer in flight when no piece's
    // worth would be left to hold. 4 MiB pieces: 2 in flight, 48 MiB held;
    // 8 MiB: 2, 32 MiB; 16 MiB: 1, 16 MiB.
    static constexpr uint32_t streamInflightPieces(int64_t pieceLength) {
        const uint32_t inflight = inflightPieces(pieceLength);
        if (inflight == 0) return 0;
        return kPieceMemory / pieceLength - kSparePieceBuffers - inflight >= 1 ? inflight : inflight - 1;
    }
    static constexpr int64_t streamHeldBytes(int64_t pieceLength) {
        return kPieceMemory - (streamInflightPieces(pieceLength) + kSparePieceBuffers) * pieceLength;
    }
    // What the installer takes next to them, as it does after a download: its
    // 1 MiB block, the 4 MiB NCZ output and the zstd window (8 MiB at the
    // levels nsz uses without --long).
    static constexpr int64_t kInstallerMemory = 16 * 1024 * 1024;
    // RAM a stream keeps for the pieces it uploads once the installer took
    // them: what is spare beside its own memory and a 64 MiB reserve, in whole
    // pieces, at most kSeedCacheMax (kAppletSeedCacheMax in applet mode) and
    // `limit` when set. Uploads go at 1 MiB/s: more would not pay.
    static constexpr uint64_t kSeedCacheMax = 128ull * 1024 * 1024;
    static constexpr uint64_t kAppletSeedCacheMax = 32ull * 1024 * 1024;
    static constexpr uint64_t seedCacheBytes(bool applet, uint64_t freeBytes, uint64_t pieceLength,
                                             uint64_t limit) {
        const uint64_t taken = kPieceMemory + kInstallerMemory + 64ull * 1024 * 1024;
        uint64_t bytes = freeBytes > taken ? freeBytes - taken : 0;
        const uint64_t most = applet ? kAppletSeedCacheMax : kSeedCacheMax;
        if (bytes > most) bytes = most;
        if (limit > 0 && bytes > limit) bytes = limit;
        return pieceLength > 0 ? bytes / pieceLength * pieceLength : 0;
    }
    // Block requests in flight per peer (16 KiB each).
    static constexpr uint32_t kRequestPipeline = 16;
    static constexpr size_t kMaxTorrentFileSize = 4 * 1024 * 1024;
    // Above this the engine stores files flat, outside the torrent's folder.
    static constexpr uint32_t kMaxFiles = 1024;
    // The torrents of magnet links kept on the card (see stepFetch): a few KB
    // each, tens for a game of thousands of pieces.
    // Whole pages of the library are fetched ahead (50 games a page): the
    // ones of the page shown are never the ones that go.
    static constexpr size_t kKeptTorrents = 1024;
    static constexpr uintmax_t kKeptTorrentBytes = 64 * 1024 * 1024;
    // How long a magnet link asks for its file list before it fails.
    static constexpr uint32_t kMetadataTimeoutMs = 60 * 1000;
    // A game of the page fetched ahead: one without peers does not hold the page.
    static constexpr uint32_t kPrefetchTimeoutMs = 20 * 1000;

    // Where the user puts .torrent files, where downloads go, and where the
    // queue and its copies of the .torrent files are kept.
    static std::string torrentsFolder();
    static std::string downloadsFolder();
    static std::string stateFolder();

    static TorrentService& instance();

    // main, before the loop: loads the queue of the last run. Paused stays
    // paused; what was downloading waits its turn again.
    void start(const std::string& stateDir = stateFolder());
    // main, after the loop: stops, checkpoints, saves and joins every thread.
    void shutdown();

    // Nested: each suspend needs one resumeAll. UI thread; `stopped` runs on
    // the UI thread once no socket or file of the engine is open. That takes
    // at most about two seconds: an announce thread still inside the resolver
    // by then ends on its own (shutdown joins it).
    void suspend(std::function<void()> stopped);
    void resumeAll();
    bool suspended() const;

    // Uploading while it downloads, and seeding once it is done. On by
    // default; off stops a seed at once.
    void setLiveSeeding(bool on);
    // Where the next engine listens for peers; 0: a port the system picks.
    void setListenPort(uint16_t port);
    // RAM for pieces that never reach the card (installed as they come), so
    // they can be uploaded. 0: what is free beside the stream's own memory and
    // a 64 MiB reserve, in whole pieces; above 0, no more than that.
    void setSeedCacheLimit(uint64_t bytes);

    static TorrentRefusal inspect(const std::string& torrentPath, TorrentInfo& info);
    // Queues the torrent. `files`: indices into TorrentInfo::files, empty for
    // all; files left out take no space. It downloads into
    // <destDir>/<name>.part and becomes <destDir>/<name> when whole.
    // `stream`: its packages install as they come, on `install` (see
    // TorrentStatus::stream); ignored without a package among the files.
    TorrentRefusal submitTorrentFile(const std::string& torrentPath, const std::string& destDir,
                                     const std::vector<uint32_t>& files = {},
                                     TorrentInstall install = TorrentInstall::Unset, bool stream = false);
    // Queues a magnet link: FetchingInfo until a peer sends its file list
    // (trackers and x.pe peers of the link only: no DHT, no peer exchange),
    // which does not wait for the download in front of it. Then Queued, or
    // Choosing when it has several files. `name` is shown until then.
    // ask: Choosing also with one file: nothing is downloaded before
    // chooseFiles, which is what the download sheet calls.
    TorrentRefusal submitMagnet(const std::string& magnet, const std::string& destDir,
                                const std::string& name = {}, bool ask = false);
    // The files of a Choosing one. False when `id` is not Choosing.
    bool pendingFiles(const std::string& id, TorrentInfo& info) const;
    // A Choosing one becomes Queued with these files; empty for all.
    // `stream`: as in submitTorrentFile, on the place setInstall said.
    TorrentRefusal chooseFiles(const std::string& id, const std::vector<uint32_t>& files, bool stream = false);
    // The games of the library on the screen: their file lists are fetched
    // before they are downloaded and kept on the card, where submitMagnet
    // finds them at once. Nothing is queued.
    struct PrefetchItem {
        std::string id;      // the info hash, in hex
        bool sheet = false;  // the sheet's game: the whole kMetadataTimeoutMs
        // Worker thread, unlocked, once the card has no list of `id`: the
        // magnet link and the catalog's bencoded info dictionary, which is
        // kept as is when it is the link's (no peer is asked then).
        std::function<bool(std::string& magnet, std::vector<uint8_t>& infoDict)> details;
    };
    // The busy are shown as fetching; nothing asked yet is Unknown.
    enum class PrefetchState { Unknown, Busy, Ready, Failed };
    // In order, one at a time, after the card and the catalog. It replaces the
    // list: the ones that wait no longer and are not in it are forgotten; the
    // fetch running ends and is kept. One that failed is asked again when it
    // comes back in a new list, and with the whole time when it is the
    // sheet's. It shares the one fetch of file lists: a magnet link in the
    // queue that waits for its own goes first, and one of the same link takes
    // this fetch over. Suspended with the rest.
    void prefetch(std::vector<PrefetchItem> items);
    // The list emptied and the fetch running stopped.
    void stopPrefetch();
    // The games of the list (and the one being asked) by id; one not in it is
    // Unknown. Any thread, a short lock: read again when prefetchVersion changes.
    std::map<std::string, PrefetchState> prefetchStates() const;
    // Goes up with each change of a state.
    unsigned prefetchVersion() const { return prefetchVersion_.load(); }
    // Where the prefetch says what it did (library.log). Any thread.
    void setNotes(std::function<void(const std::string&)> note);
    // What the trackers' announces of a file list fetch said of a game, when
    // one answered: id, seeding and downloading (-1 when they did not say;
    // this console among them, asking), and how many peers they gave, each
    // once (at least 1 when the list came). Called on the worker thread,
    // unlocked; set before start().
    void setSwarms(
        std::function<void(const std::string& id, int32_t seeders, int32_t leechers, int32_t peers)> swarms);
    // The info hash of a magnet link, in hex, or empty.
    static std::string magnetId(const std::string& magnet);
    // Test hook: 0 puts kMetadataTimeoutMs back.
    // `pageMs`: the time of a game of the page; 0 puts kPrefetchTimeoutMs back.
    void debugMetadataTimeout(uint32_t ms, uint32_t pageMs = 0);

    // Where it installs: said with the download, or changed when that place filled up.
    void setInstall(const std::string& id, TorrentInstall install);
    void pause(const std::string& id);
    void resume(const std::string& id);  // a Paused or Failed one
    void cancel(const std::string& id);  // out of the queue; deletes what it downloaded
    // A Done one out of the queue; its files stay. Its seed is closed before
    // this returns, so the files can go.
    void clear(const std::string& id);
    void pauseAll();
    void resumePaused();

    // In queue order.
    std::vector<TorrentStatus> snapshot() const;
    // The chosen files of a Done one, where they are on the card.
    std::vector<TorrentFile> finishedFiles(const std::string& id) const;
    // 0 for every second it was not downloading. All 0 for an unknown id.
    TorrentSpeedHistory::Samples speedHistory(const std::string& id) const;

    int subscribe(std::function<void(const TorrentEvent&)> listener);
    void unsubscribe(int token);

  private:
    struct Task;
    struct FetchJob;
    using Clock = std::chrono::steady_clock;
    enum class StreamStep { Wait, Open, Finish, Fail };

    TorrentService() = default;

    void worker();
    // Worker thread, unlocked.
    bool openEngine(Task& task, std::string& error);
    void closeEngine(Task& task, bool checkpoint);
    // Lock held; unlocks while it opens seed_'s engine, from its files on
    // the card. False when it has none there.
    bool openSeeder(std::unique_lock<std::mutex>& lock);
    // A stream's seed cache, while live seeding is on.
    void applySeedCache(Task& task);
    // Lock held; unlocks while it closes seed_'s engine.
    void closeSeeder(std::unique_lock<std::mutex>& lock);
    bool finish(Task& task, std::string& error);
    // Lock held. What a streamed one does next: wait for its installer, open
    // its engine, finish, or fail with `error`.
    StreamStep stepStream(Task& task, std::string& error);
    // Lock held; unlock while they touch the card. True when something changed.
    bool stepFetch(std::unique_lock<std::mutex>& lock);
    void fetched(std::unique_lock<std::mutex>& lock, FetchJob& job);
    // Lock held: makes it fetch_ and starts its thread.
    void startFetch(const std::shared_ptr<FetchJob>& job);
    // Lock held.
    std::shared_ptr<Task> find(const std::string& id) const;
    TorrentRefusal refusalFor(const Task& task) const;
    void post(TorrentEvent event);
    void load();
    // Unlocks while writing.
    void save(std::unique_lock<std::mutex>& lock);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    bool started_ = false;
    bool quitting_ = false;
    int suspended_ = 0;
    std::vector<std::function<void()>> stoppedWaiters_;
    // Read by the worker unlocked, as it opens an engine.
    std::atomic<bool> liveSeeding_{true};
    std::atomic<uint16_t> listenPort_{kDefaultListenPort};
    std::atomic<uint64_t> seedCacheLimit_{0};
    // The Done one that seeds, its engine open or not (suspended). Worker only.
    std::shared_ptr<Task> seed_;
    std::condition_variable seedClosed_;

    std::string stateDir_;
    std::vector<std::shared_ptr<Task>> tasks_;
    bool dirty_ = false;
    Clock::time_point nextSave_{};

    // The prefetch (see prefetch()): the list, and what is known of its games.
    struct Prefetched {
        PrefetchState state = PrefetchState::Busy;
        bool looked = false;      // the card and the catalog were
        bool triedWhole = false;  // asked with the whole time
        std::string magnet;
    };
    std::vector<PrefetchItem> prefetchList_;
    std::map<std::string, Prefetched> prefetched_;
    bool prefetchStopped_ = false;
    std::atomic<unsigned> prefetchVersion_{0};
    void setPrefetched(const std::string& id, PrefetchState state);
    std::vector<std::string> prefetchIds() const;  // of the list, kept on the card
    std::function<void(const std::string&)> notes_;
    std::function<void(const std::string&, int32_t, int32_t, int32_t)> swarms_;
    bool metaTrimDue_ = false;  // a file list was kept: trimMeta before the next fetch
    void note(const std::string& line) const;
    // Lock held; unlocks while it touches the card. True when it did something.
    bool stepPrefetch(std::unique_lock<std::mutex>& lock);

    std::shared_ptr<FetchJob> fetch_;                 // the magnet link being asked about
    std::vector<std::shared_ptr<FetchJob>> zombies_;  // told to stop, still in the resolver
    uint32_t metadataTimeoutMs_ = kMetadataTimeoutMs;
    uint32_t prefetchTimeoutMs_ = kPrefetchTimeoutMs;
    // Lock held: the prefetch running gets the time of what its game is now.
    void retimeFetch();

    int nextToken_ = 1;
    std::map<int, std::function<void(const TorrentEvent&)>> listeners_;
};
