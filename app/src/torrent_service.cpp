//
//  torrent_service.cpp
//  Equinox
//

#include "torrent_service.hpp"

#include "emu/DataRoot.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "torrent/core/torrent.h"
#include "torrent/core/util.h"

#include <borealis.hpp>
#include <curl/curl.h>
#include <jansson.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr auto kProgressEvery = std::chrono::milliseconds(500);
constexpr auto kCheckpointEvery = std::chrono::seconds(15);
constexpr auto kSaveEvery = std::chrono::seconds(2);
constexpr const char* kPartSuffix = ".part";
constexpr const char* kCheckpointFile = "bitfield";
constexpr const char* kQueueFile = "queue.json";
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
TorrentRefusal parse(const std::vector<uint8_t>& data, metainfo_t& mi, bool& parsed) {
    parsed = !data.empty() && metainfo_parse(data.data(), data.size(), &mi);
    if (!parsed) return TorrentRefusal::NotTorrent;
    if (mi.num_trackers == 0) return TorrentRefusal::NoTracker;
    if (mi.piece_length > TorrentService::kMaxPieceLength) return TorrentRefusal::PiecesTooLarge;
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
    default:
        return "queued";  // what was downloading waits its turn again
    }
}

bool isId(const std::string& id) {
    return id.size() == 40 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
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

    // Worker thread only.
    torrent_t* engine = nullptr;
    uint32_t checkpointPieces = 0;
    Clock::time_point nextCheckpoint{};
    Clock::time_point nextEvent{};

    ~Task() {
        if (parsed) metainfo_free(&mi);
    }

    static std::shared_ptr<Task> make(const std::vector<uint8_t>& data, const std::string& destDir,
                                      std::vector<uint32_t> files, TorrentRefusal& refusal) {
        auto task = std::make_shared<Task>();
        metainfo_t& mi = task->mi;
        refusal = parse(data, mi, task->parsed);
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
        for (uint32_t i = 0; i < mi.num_files; i++) {
            const bool chosen =
                files.empty() || std::binary_search(files.begin(), files.end(), i);
            task->configs[i].mode = chosen ? STORAGE_FILE_DISK : STORAGE_FILE_SKIP;
            const mi_file_t& file = mi.files[i];
            if (!chosen || file.length <= 0) continue;
            chosenBytes += static_cast<uint64_t>(file.length);
            const int64_t from = std::max(file.offset / mi.piece_length, last + 1);
            const int64_t to = (file.offset + file.length - 1) / mi.piece_length;
            if (to >= from) needed += to - from + 1;
            last = std::max(last, to);
        }
        if (chosenBytes == 0) {
            refusal = TorrentRefusal::NoFiles;
            return nullptr;
        }
        task->files = std::move(files);
        task->leftOutPieces = mi.num_pieces - static_cast<uint32_t>(needed);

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
    log_set_sink(logLine);
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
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
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    tasks_.clear();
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
    if (parsed) metainfo_free(&mi);
    return refusal;
}

TorrentRefusal TorrentService::submitTorrentFile(const std::string& torrentPath,
                                                 const std::string& destDir,
                                                 const std::vector<uint32_t>& files) {
    const std::vector<uint8_t> data = readFile(torrentPath, kMaxTorrentFileSize);
    TorrentRefusal refusal = TorrentRefusal::None;
    const std::shared_ptr<Task> task = Task::make(data, destDir, files, refusal);
    if (!task) {
        brls::Logger::warning("TorrentService: {} refused ({})", torrentPath,
                              static_cast<int>(refusal));
        return refusal;
    }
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

// Two entries never share a torrent or a place on the card: the .part folder
// and the final name are both made from the torrent's name.
TorrentRefusal TorrentService::refusalFor(const Task& task) const {
    for (const std::shared_ptr<Task>& other : tasks_) {
        const bool same = other->status.id == task.status.id;
        if (same && other->status.state == TorrentState::Done) continue;
        if (same) return TorrentRefusal::Queued;
        if (other->finalPath == task.finalPath && other->status.state != TorrentState::Done)
            return TorrentRefusal::NameTaken;
    }
    return TorrentRefusal::None;
}

std::shared_ptr<TorrentService::Task> TorrentService::find(const std::string& id) const {
    for (const std::shared_ptr<Task>& task : tasks_)
        if (task->status.id == id) return task;
    return nullptr;
}

void TorrentService::pause(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Task> task = find(id);
    if (!task || !running(task->status.state)) return;
    task->status.state = TorrentState::Paused;
    task->status.pause = TorrentPause::User;
    task->status.downBps = 0;
    task->status.peers = 0;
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
    status.state = TorrentState::Queued;
    status.pause = TorrentPause::None;
    status.error.clear();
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
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = std::find_if(tasks_.begin(), tasks_.end(), [&id](const auto& task) {
            return task->status.id == id && task->status.state == TorrentState::Done;
        });
        if (it == tasks_.end()) return;
        const std::shared_ptr<Task> task = *it;
        tasks_.erase(it);
        dirty_ = true;
        copy = stateDir_ + "/" + id + ".torrent";
        post(TorrentEvent{task->status, true});
        wake_.notify_all();
    }
    std::error_code ec;
    fs::remove(emu::fromUtf8(copy), ec);
}

void TorrentService::pauseAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::shared_ptr<Task>& task : tasks_) {
        if (!running(task->status.state)) continue;
        task->status.state = TorrentState::Paused;
        task->status.pause = TorrentPause::User;
        task->status.downBps = 0;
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
        task->status.state = TorrentState::Queued;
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
//    "files": [chosen indices], absent for all}]}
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
        if (!isId(id) || dest.empty() || find(id)) continue;
        std::vector<uint32_t> files;
        size_t at;
        json_t* file;
        json_array_foreach(json_object_get(entry, "files"), at, file) {
            if (json_is_integer(file) && json_integer_value(file) >= 0)
                files.push_back(static_cast<uint32_t>(json_integer_value(file)));
        }
        TorrentRefusal refusal = TorrentRefusal::None;
        const std::shared_ptr<Task> task = Task::make(
            readFile(stateDir_ + "/" + id + ".torrent", kMaxTorrentFileSize), dest, files, refusal);
        if (!task || task->status.id != id) {
            brls::Logger::warning("TorrentService: dropped {} from the saved queue", id);
            continue;
        }
        TorrentStatus& status = task->status;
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
    options.files = task.configs.data();
    options.max_inflight_pieces = kMaxInflightPieces;
    options.request_pipeline_limit = kRequestPipeline;
    options.have_bitfield = bitfield.empty() ? nullptr : bitfield.data();
    options.have_bitfield_len = static_cast<uint32_t>(bitfield.size());
    task.engine = torrent_create_ex(&task.mi, 0, task.partDir.c_str(), &options);
    if (!task.engine) {
        error = storage_open_error();
        if (error.empty()) error = "out of memory";
        return false;
    }
    task.checkpointPieces = 0;
    task.nextCheckpoint = Clock::now() + kCheckpointEvery;
    return true;
}

// Leaves no socket or open file of the engine behind, and no thread but an
// announce still waiting for its tracker (see torrent_destroy).
void TorrentService::closeEngine(Task& task, bool checkpoint) {
    if (!task.engine) return;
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
    fs::rename(part / emu::fromUtf8(task.mi.name), emu::fromUtf8(task.finalPath), ec);
    if (ec) {
        error = "rename: " + ec.message();
        return false;
    }
    fs::remove_all(part, ec);
    return true;
}

void TorrentService::worker() {
    std::unique_lock<std::mutex> lock(mutex_);
    std::shared_ptr<Task> task;  // the one whose engine is open
    for (;;) {
        const bool allowed = !quitting_ && suspended_ == 0;
        if (task && !(allowed && !task->cancelled && running(task->status.state))) {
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
            dirty_ = true;  // how far it got
            task->live = false;
            task.reset();
            continue;
        }
        if (quitting_) break;

        if (allowed) {
            const auto gone = std::find_if(tasks_.begin(), tasks_.end(),
                                           [](const auto& other) { return other->cancelled; });
            if (gone != tasks_.end()) {
                const std::shared_ptr<Task> cancelled = *gone;
                tasks_.erase(gone);
                dirty_ = true;
                const std::string copy = stateDir_ + "/" + cancelled->status.id + ".torrent";
                lock.unlock();
                std::error_code ec;
                fs::remove_all(emu::fromUtf8(cancelled->partDir), ec);
                fs::remove(emu::fromUtf8(copy), ec);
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
            if (!stoppedWaiters_.empty()) {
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
            wake_.wait(lock);
            continue;
        }
        if (dirty_ && Clock::now() >= nextSave_) {
            save(lock);
            continue;
        }

        std::string error;
        bool failed = false, done = false, diskFull = false;
        torrent_stat_t stat{};
        lock.unlock();
        if (!task) {
            if (openEngine(*current, error))
                task = current;
            else
                failed = true;
        }
        bool checkpointed = false;
        if (task) {
            const int result = torrent_tick(task->engine);
            torrent_stat(task->engine, &stat);
            const Clock::time_point now = Clock::now();
            if (result < 0) {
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
            // The engine counts the pieces of left-out files as done.
            status.bytesDone = std::min<uint64_t>(
                stat.completed_bytes - std::min(stat.completed_bytes, stat.skipped_bytes),
                status.bytesTotal);
            status.piecesDone = std::min(
                stat.num_pieces_done - std::min(stat.num_pieces_done, current->leftOutPieces),
                status.piecesTotal);
            status.downBps = stat.speed_bps;
            status.peers = stat.num_active_peers;
            // A pause that arrived during the tick stays.
            if (running(status.state))
                status.state = stat.verifying ? TorrentState::Verifying : TorrentState::Running;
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
            status.peers = 0;
            if (done && !failed) {
                status.bytesDone = status.bytesTotal;
                status.piecesDone = status.piecesTotal;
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
    save(lock);
    lock.unlock();
    // No thread may outlive the app: the next program needs its memory.
    torrent_reap_announces(1);
}
