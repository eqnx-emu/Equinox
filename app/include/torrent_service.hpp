//
//  torrent_service.hpp
//  Equinox
//
//  The torrent queue: any number of torrents, one downloading at a time, the
//  others waiting in the order they came. The engine is the one in
//  app/src/torrent/core: TCP peers and trackers only, never uploading. One
//  worker thread owns it. The queue is saved and comes back after a restart.
//  All methods are thread-safe; listeners and `stopped` callbacks run on the
//  UI thread.
//

#pragma once

#include <array>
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

// Queued: waits its turn, also while a suspend is in force.
enum class TorrentState { Queued, Verifying, Running, Paused, Failed, Done };
// Why a Paused one is paused. DiskFull: resume tries again.
enum class TorrentPause { None, User, DiskFull };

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

// Why a .torrent was not taken.
enum class TorrentRefusal {
    None,
    NotTorrent,      // unreadable, too large or not a torrent
    NoTracker,       // peers are only found through trackers
    PiecesTooLarge,  // over kMaxPieceLength
    TooManyFiles,    // over kMaxFiles
    NoFiles,         // nothing chosen, or a file that is not in it
    Exists,          // <destDir>/<name> is there already
    Queued,          // already in the queue
    NameTaken,       // another torrent of the queue downloads to the same name
    NotSaved,        // the queue's copy of the .torrent could not be written
};

class TorrentService {
  public:
    // What bounds the engine's memory next to a stream. The peer cap is
    // MAX_PEERS in torrent/core/peer.h (16).
    // Piece buffers alive at once: downloading or being hashed.
    static constexpr uint32_t kMaxInflightPieces = 2;
    // Block requests in flight per peer (16 KiB each).
    static constexpr uint32_t kRequestPipeline = 16;
    // The engine holds up to kMaxInflightPieces + 2 buffers of one piece (a
    // recycled one and the one it verifies with): 16 MiB at this size.
    static constexpr int64_t kMaxPieceLength = 4 * 1024 * 1024;
    static constexpr size_t kMaxTorrentFileSize = 4 * 1024 * 1024;
    // Above this the engine stores files flat, outside the torrent's folder.
    static constexpr uint32_t kMaxFiles = 1024;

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

    static TorrentRefusal inspect(const std::string& torrentPath, TorrentInfo& info);
    // Queues the torrent. `files`: indices into TorrentInfo::files, empty for
    // all; files left out take no space. It downloads into
    // <destDir>/<name>.part and becomes <destDir>/<name> when whole.
    TorrentRefusal submitTorrentFile(const std::string& torrentPath, const std::string& destDir,
                                     const std::vector<uint32_t>& files = {});
    void pause(const std::string& id);
    void resume(const std::string& id);  // a Paused or Failed one
    void cancel(const std::string& id);  // out of the queue; deletes what it downloaded
    void clear(const std::string& id);   // a Done one out of the queue; its files stay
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
    using Clock = std::chrono::steady_clock;

    TorrentService() = default;

    void worker();
    // Worker thread, unlocked.
    bool openEngine(Task& task, std::string& error);
    void closeEngine(Task& task, bool checkpoint);
    bool finish(Task& task, std::string& error);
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

    std::string stateDir_;
    std::vector<std::shared_ptr<Task>> tasks_;
    bool dirty_ = false;
    Clock::time_point nextSave_{};

    int nextToken_ = 1;
    std::map<int, std::function<void(const TorrentEvent&)>> listeners_;
};
