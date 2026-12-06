//
//  torrent_service.hpp
//  Equinox
//
//  One torrent at a time, downloaded by the engine in app/src/torrent/core:
//  one file, TCP peers and trackers only, never uploading. One worker thread
//  owns the engine. All methods are thread-safe; listeners and `stopped`
//  callbacks run on the UI thread.
//

#pragma once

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

// Queued: waits for the worker, also while a suspend is in force.
enum class TorrentState { Queued, Verifying, Running, Paused, Failed, Done };

struct TorrentStatus {
    std::string id;  // the info hash in hex; empty when there is no torrent
    std::string name;
    TorrentState state = TorrentState::Queued;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    uint64_t downBps = 0;
    uint32_t peers = 0;  // connected and past the handshake
    uint32_t piecesDone = 0;
    uint32_t piecesTotal = 0;
    std::string error;  // Failed only
};

struct TorrentEvent {
    TorrentStatus status;
    bool removed = false;  // cancelled: the torrent and its partial file are gone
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

    static TorrentService& instance();

    void start();     // main, before the loop
    void shutdown();  // main, after the loop: stops, checkpoints and joins

    // Nested: each suspend needs one resumeAll. UI thread; `stopped` runs on
    // the UI thread once no socket, thread or file of the engine is left.
    void suspend(std::function<void()> stopped);
    void resumeAll();
    bool suspended() const;

    // Downloads the one file of `torrentPath` into `destDir`, as
    // <name>.part until it is whole. Picks up the partial file of an earlier
    // run. False when a torrent is active, the file is not a usable
    // single-file torrent, or <destDir>/<name> exists.
    bool submitTorrentFile(const std::string& torrentPath, const std::string& destDir);
    void pause(const std::string& id);
    void resume(const std::string& id);  // a Paused or Failed one
    void cancel(const std::string& id);  // deletes the partial file

    TorrentStatus snapshot() const;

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
    void post(TorrentEvent event);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    bool started_ = false;
    bool quitting_ = false;
    int suspended_ = 0;
    std::vector<std::function<void()>> stoppedWaiters_;

    std::shared_ptr<Task> task_;

    int nextToken_ = 1;
    std::map<int, std::function<void(const TorrentEvent&)>> listeners_;
};
