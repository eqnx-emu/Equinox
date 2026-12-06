//
//  torrent_service.cpp
//  Equinox
//

#include "torrent_service.hpp"

#include "emu/PathUtf8.hpp"
#include "torrent/core/torrent.h"
#include "torrent/core/util.h"

#include <borealis.hpp>
#include <curl/curl.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;

namespace {

constexpr auto kProgressEvery = std::chrono::milliseconds(500);
constexpr auto kCheckpointEvery = std::chrono::seconds(15);
constexpr const char* kPartSuffix = ".part";
// Not ".resume": that one belongs to HttpDownload.
constexpr const char* kCheckpointSuffix = ".bitfield";
constexpr char kCheckpointMagic[8] = {'E', 'Q', 'T', 'O', 'R', '1', 0, 0};

void logLine(const char* line) { brls::Logger::debug("Torrent: {}", line); }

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

uint32_t bitfieldSize(const metainfo_t& mi) { return (mi.num_pieces + 7) / 8; }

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
// real name. Without a checkpoint the engine hashes the whole partial file.
bool saveCheckpoint(const std::string& path, const metainfo_t& mi,
                    const std::vector<uint8_t>& bitfield) {
    const fs::path target = emu::fromUtf8(path);
    const fs::path temporary = emu::fromUtf8(path + ".tmp");
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        const uint32_t n = mi.num_pieces;
        const char pieces[4] = {char(n), char(n >> 8), char(n >> 16), char(n >> 24)};
        out.write(kCheckpointMagic, sizeof(kCheckpointMagic));
        out.write(reinterpret_cast<const char*>(mi.info_hash), sizeof(mi.info_hash));
        out.write(pieces, sizeof(pieces));
        out.write(reinterpret_cast<const char*>(bitfield.data()),
                  static_cast<std::streamsize>(bitfield.size()));
        out.flush();
        if (!out) return false;
    }
    std::error_code ec;
    fs::remove(target, ec);  // the SD card's rename does not replace
    fs::rename(temporary, target, ec);
    return !ec;
}

}  // namespace

struct TorrentService::Task {
    // Guarded by the service mutex.
    TorrentStatus status;
    bool cancelled = false;

    // Set by submit, then constant. The engine borrows `mi` and `destDir`.
    metainfo_t mi{};
    bool parsed = false;
    std::string destDir;
    std::string finalPath;
    std::string partPath;
    std::string checkpointPath;

    // Worker thread only.
    torrent_t* engine = nullptr;
    uint32_t checkpointPieces = 0;
    Clock::time_point nextCheckpoint{};
    Clock::time_point nextEvent{};

    ~Task() {
        if (parsed) metainfo_free(&mi);
    }
};

TorrentService& TorrentService::instance() {
    static TorrentService service;
    return service;
}

void TorrentService::start() {
    curl_global_init(CURL_GLOBAL_ALL);
    log_set_sink(logLine);
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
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
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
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

bool TorrentService::submitTorrentFile(const std::string& torrentPath,
                                       const std::string& destDir) {
    const std::vector<uint8_t> data = readFile(torrentPath, kMaxTorrentFileSize);
    auto task = std::make_shared<Task>();
    if (data.empty() || !metainfo_parse(data.data(), data.size(), &task->mi)) {
        brls::Logger::warning("TorrentService: {} is not a torrent", torrentPath);
        return false;
    }
    task->parsed = true;
    metainfo_t& mi = task->mi;
    const std::string name = mi.name;
    // The name is the file: no folders, and room for the .part suffix.
    if (mi.is_multi || mi.num_files != 1 || name.find('/') != std::string::npos ||
        name.size() + strlen(kPartSuffix) >= sizeof(mi.files[0].path)) {
        brls::Logger::warning("TorrentService: {} is not a single-file torrent", torrentPath);
        return false;
    }
    if (mi.piece_length > kMaxPieceLength) {
        brls::Logger::warning("TorrentService: pieces of {} bytes are too large",
                              static_cast<long long>(mi.piece_length));
        return false;
    }
    if (mi.num_trackers == 0) {
        brls::Logger::warning("TorrentService: {} has no tracker", torrentPath);
        return false;
    }

    task->destDir = destDir;
    task->finalPath = destDir + "/" + name;
    task->partPath = task->finalPath + kPartSuffix;
    task->checkpointPath = task->partPath + kCheckpointSuffix;
    std::error_code ec;
    if (fs::exists(emu::fromUtf8(task->finalPath), ec)) {
        brls::Logger::warning("TorrentService: {} exists", task->finalPath);
        return false;
    }
    snprintf(mi.files[0].path, sizeof(mi.files[0].path), "%s%s", name.c_str(), kPartSuffix);

    char id[41];
    hex20(id, mi.info_hash);
    task->status.id = id;
    task->status.name = name;
    task->status.bytesTotal = static_cast<uint64_t>(mi.total_length);
    task->status.piecesTotal = mi.num_pieces;

    std::lock_guard<std::mutex> lock(mutex_);
    if (task_ && (running(task_->status.state) || task_->status.state == TorrentState::Paused))
        return false;
    task_ = task;
    post(TorrentEvent{task->status});
    wake_.notify_all();
    return true;
}

void TorrentService::pause(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!task_ || task_->status.id != id || !running(task_->status.state)) return;
    task_->status.state = TorrentState::Paused;
    task_->status.downBps = 0;
    task_->status.peers = 0;
    post(TorrentEvent{task_->status});
    wake_.notify_all();
}

void TorrentService::resume(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!task_ || task_->status.id != id) return;
    TorrentStatus& status = task_->status;
    if (status.state != TorrentState::Paused && status.state != TorrentState::Failed) return;
    status.state = TorrentState::Queued;
    status.error.clear();
    post(TorrentEvent{status});
    wake_.notify_all();
}

void TorrentService::cancel(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!task_ || task_->status.id != id) return;
    task_->cancelled = true;
    wake_.notify_all();
}

TorrentStatus TorrentService::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return task_ ? task_->status : TorrentStatus{};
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

bool TorrentService::openEngine(Task& task, std::string& error) {
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(task.destDir), ec);

    // A new download has nothing to hash: an empty bitfield skips the scan.
    // A partial file without its checkpoint is hashed from the start.
    std::vector<uint8_t> bitfield;
    if (!fs::exists(emu::fromUtf8(task.partPath), ec))
        bitfield.assign(bitfieldSize(task.mi), 0);
    else
        bitfield = loadCheckpoint(task.checkpointPath, task.mi);

    torrent_options_t options{};
    options.max_inflight_pieces = kMaxInflightPieces;
    options.request_pipeline_limit = kRequestPipeline;
    options.have_bitfield = bitfield.empty() ? nullptr : bitfield.data();
    options.have_bitfield_len = static_cast<uint32_t>(bitfield.size());
    task.engine = torrent_create_ex(&task.mi, 0, task.destDir.c_str(), &options);
    if (!task.engine) {
        error = storage_open_error();
        if (error.empty()) error = "out of memory";
        return false;
    }
    task.checkpointPieces = 0;
    task.nextCheckpoint = Clock::now() + kCheckpointEvery;
    return true;
}

// Leaves no socket, thread or open file of the engine behind.
void TorrentService::closeEngine(Task& task, bool checkpoint) {
    if (!task.engine) return;
    if (checkpoint) {
        std::vector<uint8_t> bitfield(bitfieldSize(task.mi));
        // 0 while the engine still hashes a partial file: nothing to save.
        if (torrent_copy_have_bitfield(task.engine, bitfield.data(),
                                       static_cast<uint32_t>(bitfield.size())) &&
            !saveCheckpoint(task.checkpointPath, task.mi, bitfield))
            brls::Logger::warning("TorrentService: could not save {}", task.checkpointPath);
    }
    torrent_destroy(task.engine);
    task.engine = nullptr;
}

// Every piece is verified: the partial file takes its name.
bool TorrentService::finish(Task& task, std::string& error) {
    closeEngine(task, false);
    std::error_code ec;
    fs::rename(emu::fromUtf8(task.partPath), emu::fromUtf8(task.finalPath), ec);
    if (ec) {
        error = "rename: " + ec.message();
        return false;
    }
    fs::remove(emu::fromUtf8(task.checkpointPath), ec);
    return true;
}

void TorrentService::worker() {
    std::unique_lock<std::mutex> lock(mutex_);
    std::shared_ptr<Task> task;  // the one whose engine is open
    for (;;) {
        std::shared_ptr<Task> current = task_;
        const bool mayRun = !quitting_ && suspended_ == 0 && current && !current->cancelled &&
                            running(current->status.state);

        if (task && !(mayRun && task == current)) {
            const bool checkpoint = !task->cancelled;
            lock.unlock();
            closeEngine(*task, checkpoint);
            lock.lock();
            if (!task->cancelled && running(task->status.state)) {
                task->status.state = TorrentState::Queued;
                task->status.downBps = 0;
                task->status.peers = 0;
                post(TorrentEvent{task->status});
            }
            task.reset();
            continue;
        }
        if (quitting_) break;

        if (current && current->cancelled) {
            task_.reset();
            lock.unlock();
            std::error_code ec;
            // remove_all: past 4 GiB on FAT32 the partial file is a folder.
            fs::remove_all(emu::fromUtf8(current->partPath), ec);
            fs::remove(emu::fromUtf8(current->checkpointPath), ec);
            lock.lock();
            post(TorrentEvent{current->status, true});
            continue;
        }

        if (!mayRun) {
            if (!stoppedWaiters_.empty()) {
                brls::sync([waiters = std::move(stoppedWaiters_)] {
                    for (const auto& stopped : waiters)
                        if (stopped) stopped();
                });
                stoppedWaiters_.clear();
            }
            wake_.wait(lock);
            continue;
        }

        std::string error;
        bool failed = false;
        bool done = false;
        torrent_stat_t stat{};
        lock.unlock();
        if (!task) {
            if (openEngine(*current, error))
                task = current;
            else
                failed = true;
        }
        if (task) {
            const int result = torrent_tick(task->engine);
            torrent_stat(task->engine, &stat);
            const Clock::time_point now = Clock::now();
            if (result < 0) {
                error = torrent_last_error(task->engine);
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
            }
        }
        lock.lock();

        TorrentStatus& status = current->status;
        const TorrentState before = status.state;
        if (task) {
            status.bytesDone = stat.completed_bytes;
            status.piecesDone = stat.num_pieces_done;
            status.downBps = stat.speed_bps;
            status.peers = stat.num_active_peers;
            // A pause that arrived during the tick stays.
            if (running(status.state))
                status.state = stat.verifying ? TorrentState::Verifying : TorrentState::Running;
        }
        if (failed || done) {
            status.state = failed ? TorrentState::Failed : TorrentState::Done;
            status.error = failed ? (error.empty() ? "failed" : error) : std::string();
            status.downBps = 0;
            status.peers = 0;
            if (failed)
                brls::Logger::error("TorrentService: {}: {}", status.name, status.error);
            task.reset();
        }
        const Clock::time_point now = Clock::now();
        if (status.state != before || now >= current->nextEvent) {
            current->nextEvent = now + kProgressEvery;
            post(TorrentEvent{status});
        }
    }
}
