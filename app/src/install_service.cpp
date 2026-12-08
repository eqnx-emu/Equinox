//
//  install_service.cpp
//  Equinox
//

#include "install_service.hpp"

#include "emu/DataRoot.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "install/install_backend.hpp"
#include "install/install_journal.hpp"
#include "install/package_stream.hpp"
#include "install/parted_file.hpp"
#include "install/stream_buffer.hpp"
#include "torrent/core/util.h"

#include <borealis.hpp>
#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#ifdef __SWITCH__
#include <switch.h>
#include <switch-ipcext.h>
#endif

namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kBlock = 1024 * 1024;
// A power loss costs at most this much of a package that can be resumed.
constexpr uint64_t kJournalEvery = 32ull * 1024 * 1024;
constexpr auto kProgressEvery = std::chrono::milliseconds(250);
constexpr const char* kListFile = "install.json";

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool endsWith(const std::string& text, const char* suffix) {
    const size_t size = strlen(suffix);
    return text.size() >= size && text.compare(text.size() - size, size, suffix) == 0;
}

std::string baseName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// 0 base game, 1 update, 2 add-on content; -1 when the name has no title ID.
int kindOf(const std::string& path) {
    const std::string name = baseName(path);
    for (size_t at = 0; at + 16 <= name.size(); at++) {
        uint64_t id = 0;
        size_t digits = 0;
        while (digits < 16 && isxdigit(static_cast<unsigned char>(name[at + digits]))) {
            const char c = static_cast<char>(tolower(static_cast<unsigned char>(name[at + digits])));
            id = (id << 4) | static_cast<uint64_t>(c <= '9' ? c - '0' : c - 'a' + 10);
            digits++;
        }
        if (digits < 16) continue;
        // Seventeen in a row is something else.
        if (at + 16 < name.size() && isxdigit(static_cast<unsigned char>(name[at + 16]))) return -1;
        return (id & 0xFFF) == 0 ? 0 : (id & 0xFFF) == 0x800 ? 1 : 2;
    }
    return -1;
}

// The services the installer talks to, only while it does.
struct ConsoleServices {
    std::string error;
#ifdef __SWITCH__
    bool ncm = false, ns = false, es = false;
    ConsoleServices() {
        Result rc = ncmInitialize();
        ncm = R_SUCCEEDED(rc);
        if (ncm) ns = R_SUCCEEDED(rc = nsInitialize());
        if (ns) es = R_SUCCEEDED(rc = esInitialize());
        if (!es) {
            char text[96];
            snprintf(text, sizeof(text), "The console refused the installer services (0x%08x).", rc);
            error = text;
        }
    }
    ~ConsoleServices() {
        if (es) esExit();
        if (ns) nsExit();
        if (ncm) ncmExit();
    }
#endif
    ConsoleServices(const ConsoleServices&) = delete;
#ifndef __SWITCH__
    ConsoleServices() = default;
#endif
};

pkg::InstallStorageTarget backendTarget(InstallTarget target) {
    return target == InstallTarget::Internal ? pkg::InstallStorageTarget::Nand
                                             : pkg::InstallStorageTarget::SdCard;
}

std::string taskId(const std::string& id, uint32_t index) { return id + "-" + std::to_string(index); }

bool writeFile(const std::string& path, const std::string& data) {
#ifdef _WIN32
    FILE* file = _wfopen(emu::fromUtf8(path).c_str(), L"wb");
#else
    FILE* file = fopen(path.c_str(), "wb");
#endif
    if (!file) return false;
    const bool written = fwrite(data.data(), 1, data.size(), file) == data.size() && fflush(file) == 0;
    return fclose(file) == 0 && written;
}

}  // namespace

InstallService& InstallService::instance() {
    static InstallService service;
    return service;
}

std::string InstallService::stateFolder() { return std::string(emu::kDataRoot) + "/torrents/state"; }

bool InstallService::installable(const std::string& path) {
    const std::string name = lower(path);
    return endsWith(name, ".nsp") || endsWith(name, ".nsz");
}

void InstallService::order(std::vector<std::string>& paths) {
    std::stable_sort(paths.begin(), paths.end(), [](const std::string& a, const std::string& b) {
        return std::max(kindOf(a), 0) < std::max(kindOf(b), 0);
    });
}

uint64_t InstallService::sizeOf(const std::string& path) {
    pkg::PartedFile file;
    return file.open(emu::fromUtf8(path)) ? file.size() : 0;
}

uint64_t InstallService::sizeAt(const InstallStatus& status, uint32_t index) {
    if (status.streamed) return index < status.sizes.size() ? status.sizes[index] : 0;
    return index < status.paths.size() ? sizeOf(status.paths[index]) : 0;
}

bool InstallService::freeSpace(InstallTarget target, uint64_t& bytes) const {
#ifdef __SWITCH__
    if (R_FAILED(ncmInitialize())) return false;
    NcmContentStorage storage;
    s64 free = -1;
    if (R_SUCCEEDED(ncmOpenContentStorage(
            &storage, target == InstallTarget::Internal ? NcmStorageId_BuiltInUser : NcmStorageId_SdCard))) {
        if (R_FAILED(ncmContentStorageGetFreeSpaceSize(&storage, &free))) free = -1;
        ncmContentStorageClose(&storage);
    }
    ncmExit();
    if (free < 0) return false;
    bytes = static_cast<uint64_t>(free);
    return true;
#else
    (void)target;
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        dir = stateDir_;
    }
    std::error_code ec;
    const fs::space_info space = fs::space(emu::fromUtf8(dir), ec);
    if (ec) return false;
    bytes = static_cast<uint64_t>(space.available);
    return true;
#endif
}

void InstallService::start(const std::string& stateDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
    stateDir_ = stateDir;
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(stateDir_), ec);
    load();
    started_ = true;
    quitting_ = false;
    thread_ = std::thread(&InstallService::worker, this);
}

void InstallService::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) return;
        quitting_ = true;
        wake_.notify_all();
    }
    thread_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    entries_.clear();
    discards_.clear();
}

void InstallService::suspend(std::function<void()> stopped) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        suspended_++;
        if (started_ && busy_) {
            if (stoppedWaiters_.empty()) stopAsked_ = Clock::now();
            stoppedWaiters_.push_back(std::move(stopped));
            wake_.notify_all();
            return;
        }
    }
    if (stopped) stopped();
}

void InstallService::resumeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (suspended_ > 0) suspended_--;
    wake_.notify_all();
}

bool InstallService::suspended() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return suspended_ > 0;
}

void InstallService::debugBlockDelay(int ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    blockDelayMs_ = ms;
}

uint64_t InstallService::debugLongestStopMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return longestStopMs_;
}

std::shared_ptr<InstallService::Entry> InstallService::entry(const std::string& id) const {
    for (const std::shared_ptr<Entry>& entry : entries_)
        if (entry->status.id == id && !entry->cancel) return entry;
    return nullptr;
}

bool InstallService::submit(const std::string& id, const std::string& name, std::vector<std::string> paths,
                            InstallTarget target) {
    if (paths.empty()) return false;
    order(paths);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_) return false;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if ((*it)->status.id != id) {
            ++it;
            continue;
        }
        const InstallState state = (*it)->status.state;
        if (state != InstallState::Done && state != InstallState::Failed) return false;
        it = entries_.erase(it);
    }
    auto added = std::make_shared<Entry>();
    added->status.id = id;
    added->status.name = name;
    added->status.target = target;
    for (const std::string& path : paths) added->status.bytesTotal += sizeOf(path);
    added->status.paths = std::move(paths);
    entries_.push_back(added);
    dirty_ = true;
    post(InstallEvent{added->status});
    wake_.notify_all();
    return true;
}

bool InstallService::submitStream(const std::string& id, const std::string& name, std::vector<std::string> paths,
                                  std::vector<uint64_t> sizes, InstallTarget target,
                                  std::shared_ptr<pkg::StreamBuffer> buffer) {
    if (paths.empty() || paths.size() != sizes.size() || !buffer) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_) return false;
    uint32_t done = 0;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if ((*it)->status.id != id || (*it)->cancel) {
            ++it;
            continue;
        }
        const InstallStatus& old = (*it)->status;
        const bool resumable = old.streamed && old.paths == paths &&
                               (old.state == InstallState::Interrupted || old.state == InstallState::Failed ||
                                (old.state == InstallState::Queued && !(*it)->buffer));
        if (!resumable && old.state != InstallState::Done && old.state != InstallState::Failed) return false;
        if (resumable) done = old.packagesDone;
        it = entries_.erase(it);
    }
    auto added = std::make_shared<Entry>();
    added->status.id = id;
    added->status.name = name;
    added->status.target = target;
    added->status.streamed = true;
    added->status.packagesDone = done;
    for (size_t i = 0; i < sizes.size(); i++) {
        added->status.bytesTotal += sizes[i];
        if (i < done) added->status.bytesDone += sizes[i];
    }
    added->status.paths = std::move(paths);
    added->status.sizes = std::move(sizes);
    added->buffer = std::move(buffer);
    entries_.push_back(added);
    dirty_ = true;
    post(InstallEvent{added->status});
    wake_.notify_all();
    return true;
}

void InstallService::retry(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Entry> found = entry(id);
    if (!found || (found->status.streamed && !found->buffer) ||
        (found->status.state != InstallState::Failed && found->status.state != InstallState::Interrupted))
        return;
    found->status.state = InstallState::Queued;
    found->status.error.clear();
    dirty_ = true;
    post(InstallEvent{found->status});
    wake_.notify_all();
}

void InstallService::remove(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Entry> found = entry(id);
    if (!found) return;
    if (found->status.state == InstallState::Running) {
        found->cancel = true;  // the worker undoes it, then the entry goes
        wake_.notify_all();
        return;
    }
    // Its download waits for it to begin: it goes too.
    if (found->buffer) found->buffer->abort("cancelled");
    // Queued may have a journal too: a suspend parked it in the middle.
    if (found->status.state == InstallState::Interrupted || found->status.state == InstallState::Queued)
        discards_.push_back(found->status);
    entries_.erase(std::find(entries_.begin(), entries_.end(), found));
    dirty_ = true;
    post(InstallEvent{found->status, true});
    wake_.notify_all();
}

std::vector<InstallStatus> InstallService::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<InstallStatus> all;
    for (const std::shared_ptr<Entry>& entry : entries_)
        if (!entry->cancel) all.push_back(entry->status);
    return all;
}

bool InstallService::find(const std::string& id, InstallStatus& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::shared_ptr<Entry> found = entry(id);
    if (found) out = found->status;
    return found != nullptr;
}

uint64_t InstallService::installedBytes(const std::string& id) const {
    InstallStatus status;
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::shared_ptr<Entry> found = entry(id);
        if (!found || !found->status.streamed) return 0;
        status = found->status;
        dir = stateDir_;
    }
    uint64_t bytes = 0;
    const uint32_t done = std::min<uint32_t>(status.packagesDone, static_cast<uint32_t>(status.sizes.size()));
    for (uint32_t i = 0; i < done; i++) bytes += status.sizes[i];
    if (done < status.paths.size() && done < status.sizes.size()) {
        pkg::InstallJournal journal;
        if (pkg::loadInstallJournal(pkg::installJournalPath(dir, taskId(id, done)), journal) &&
            journal.packageId == status.paths[done] && journal.packageSize == status.sizes[done])
            bytes += std::min(journal.state.consumed, status.sizes[done]);
    }
    return bytes;
}

int InstallService::subscribe(std::function<void(const InstallEvent&)> listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_[nextToken_] = std::move(listener);
    return nextToken_++;
}

void InstallService::unsubscribe(int token) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_.erase(token);
}

void InstallService::post(InstallEvent event) {
    brls::sync([this, event = std::move(event)] {
        std::vector<int> tokens;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& entry : listeners_) tokens.push_back(entry.first);
        }
        for (int token : tokens) {
            std::function<void(const InstallEvent&)> listener;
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

// MARK: - The saved list
//
// {"version": 1, "installs": [{"id", "name", "target": "sd" | "internal",
//   "paths": [...], "done": packages already committed}]}
// Only what is not over: at the next start each of them is Interrupted. A
// streamed one also when over ("over": true, Done again at the start; a failed
// one comes back Interrupted): its torrent may not be, and goes on from it.
// A damaged file falls back to install.json.old.

void InstallService::load() {
    json_t* root = nullptr;
    for (const char* suffix : {"", ".old"}) {
        std::ifstream in(emu::fromUtf8(stateDir_ + "/" + kListFile + suffix), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        root = json_loadb(text.data(), text.size(), 0, nullptr);
        if (json_integer_value(json_object_get(root, "version")) == 1) break;
        json_decref(root);
        root = nullptr;
    }
    if (root) {
        size_t at;
        json_t* item;
        json_array_foreach(json_object_get(root, "installs"), at, item) {
            auto loaded = std::make_shared<Entry>();
            InstallStatus& status = loaded->status;
            const char* id = json_string_value(json_object_get(item, "id"));
            const char* name = json_string_value(json_object_get(item, "name"));
            const char* target = json_string_value(json_object_get(item, "target"));
            size_t index;
            json_t* path;
            json_array_foreach(json_object_get(item, "paths"), index, path) {
                if (json_is_string(path)) status.paths.push_back(json_string_value(path));
            }
            if (!id || !*id || status.paths.empty()) continue;
            status.id = id;
            status.name = name ? name : id;
            status.target = target && !strcmp(target, "internal") ? InstallTarget::Internal
                                                                   : InstallTarget::SdCard;
            status.state = InstallState::Interrupted;
            status.packagesDone = static_cast<uint32_t>(std::min<json_int_t>(
                std::max<json_int_t>(json_integer_value(json_object_get(item, "done")), 0),
                static_cast<json_int_t>(status.paths.size())));
            status.streamed = json_is_true(json_object_get(item, "streamed"));
            if (status.streamed && json_is_true(json_object_get(item, "over"))) {
                status.state = InstallState::Done;
                status.packagesDone = static_cast<uint32_t>(status.paths.size());
            }
            json_t* size;
            json_array_foreach(json_object_get(item, "sizes"), index, size) {
                status.sizes.push_back(static_cast<uint64_t>(std::max<json_int_t>(json_integer_value(size), 0)));
            }
            if (status.streamed && status.sizes.size() != status.paths.size()) continue;
            for (size_t i = 0; i < status.paths.size(); i++) {
                const uint64_t size = sizeAt(status, static_cast<uint32_t>(i));
                status.bytesTotal += size;
                if (i < status.packagesDone) status.bytesDone += size;
            }
            entries_.push_back(loaded);
        }
    }
    json_decref(root);
}

void InstallService::save(std::unique_lock<std::mutex>& lock) {
    dirty_ = false;
    json_t* installs = json_array();
    for (const std::shared_ptr<Entry>& entry : entries_) {
        const InstallStatus& status = entry->status;
        if (!status.streamed && (status.state == InstallState::Done || status.state == InstallState::Failed))
            continue;
        json_t* paths = json_array();
        for (const std::string& path : status.paths) json_array_append_new(paths, json_string(path.c_str()));
        json_t* item = json_pack("{s:s, s:s, s:s, s:o, s:I}", "id", status.id.c_str(), "name", status.name.c_str(),
                                 "target", status.target == InstallTarget::Internal ? "internal" : "sd", "paths",
                                 paths, "done", static_cast<json_int_t>(status.packagesDone));
        if (status.streamed) {
            json_t* sizes = json_array();
            for (uint64_t size : status.sizes) json_array_append_new(sizes, json_integer(static_cast<json_int_t>(size)));
            json_object_set_new(item, "streamed", json_true());
            json_object_set_new(item, "sizes", sizes);
            if (status.state == InstallState::Done) json_object_set_new(item, "over", json_true());
        }
        json_array_append_new(installs, item);
    }
    json_t* root = json_pack("{s:i, s:o}", "version", 1, "installs", installs);
    char* text = json_dumps(root, JSON_INDENT(2));
    json_decref(root);
    const std::string file = stateDir_ + "/" + kListFile;
    lock.unlock();
    const bool saved = text && writeFile(file + ".tmp", text) &&
                       emu::replaceKeepingBackup(emu::fromUtf8(file + ".tmp"), emu::fromUtf8(file),
                                                 emu::fromUtf8(file + ".old"));
    free(text);
    if (!saved) brls::Logger::warning("InstallService: could not save {}", file);
    lock.lock();
}

// MARK: - The worker

void InstallService::worker() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (!stoppedWaiters_.empty()) {
            longestStopMs_ = std::max<uint64_t>(
                longestStopMs_,
                static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - stopAsked_)
                        .count()));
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
        if (quitting_) break;

        std::shared_ptr<Entry> next;
        bool parked = false;  // a stream whose download stopped: it goes on when that does
        if (suspended_ == 0 && discards_.empty()) {
            for (const std::shared_ptr<Entry>& entry : entries_) {
                if (entry->status.state != InstallState::Queued || (entry->status.streamed && !entry->buffer))
                    continue;
                if (entry->buffer && entry->buffer->parked()) {
                    parked = true;
                    continue;
                }
                next = entry;
                break;
            }
        }
        if (suspended_ > 0 || (discards_.empty() && !next)) {
            if (parked && suspended_ == 0)
                wake_.wait_for(lock, std::chrono::milliseconds(200));
            else
                wake_.wait(lock);
            continue;
        }

        busy_ = true;
        if (!discards_.empty()) {
            const InstallStatus gone = discards_.front();
            discards_.erase(discards_.begin());
            lock.unlock();
            discard(gone);
            lock.lock();
            busy_ = false;
            continue;
        }

        next->status.state = InstallState::Running;
        next->status.error.clear();
        post(InstallEvent{next->status});
        save(lock);  // on the card before the console is touched
        lock.unlock();
        std::string error;
        bool anyNew = false;
        const Outcome outcome = install(next, error, anyNew);
        lock.lock();
        busy_ = false;
        next->status.writeBps = 0;
        next->status.waiting = false;
        switch (outcome) {
            case Outcome::Done:
                next->status.state = InstallState::Done;
                next->status.alreadyInstalled = !anyNew;
                next->status.bytesDone = next->status.bytesTotal;
                break;
            case Outcome::Failed:
                next->status.state = InstallState::Failed;
                next->status.error = error;
                break;
            case Outcome::Stopped:
                next->status.state = InstallState::Queued;
                // Removed just as it parked: what it left is cleaned later.
                if (next->cancel) discards_.push_back(next->status);
                break;
            case Outcome::Cancelled:
                break;
        }
        // Over: what it held of the download goes. A failed stream comes back
        // only from its torrent.
        if (outcome == Outcome::Failed && next->buffer) next->buffer->abort(error);
        if (outcome == Outcome::Done || outcome == Outcome::Failed) next->buffer.reset();
        if (next->cancel) entries_.erase(std::find(entries_.begin(), entries_.end(), next));
        dirty_ = true;
        post(InstallEvent{next->status, next->cancel});
    }
}

// Nothing of an install that will not go on stays on the console.
void InstallService::discard(const InstallStatus& status) {
    ConsoleServices services;
    // The packages before packagesDone are installed: they stay.
    for (uint32_t i = status.packagesDone; i < status.paths.size(); i++) {
        std::string error;
        if (!pkg::discardSavedInstall(stateDir_, taskId(status.id, i), error))
            brls::Logger::warning("InstallService: cleaning {}: {}", status.name, error);
    }
}

InstallService::Outcome InstallService::install(const std::shared_ptr<Entry>& entry, std::string& error,
                                                bool& anyNew) {
    ConsoleServices services;
    if (!services.error.empty()) {
        error = services.error;
        return Outcome::Failed;
    }
    uint32_t first;
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        first = entry->status.packagesDone;
        paths = entry->status.paths;
    }
    InstallStatus sized;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sized = entry->status;
    }
    uint64_t before = 0;
    for (uint32_t i = 0; i < first; i++) before += sizeAt(sized, i);
    for (uint32_t i = first; i < paths.size(); i++) {
        bool already = false;
        const Outcome outcome = installPackage(entry, i, before, error, already);
        if (outcome != Outcome::Done) {
            if (outcome == Outcome::Failed) {
                // The packages before this one are installed and stay.
                brls::Logger::warning("InstallService: {} failed: {}", paths[i], error);
            }
            return outcome;
        }
        anyNew = anyNew || !already;
        before += sizeAt(sized, i);
        std::unique_lock<std::mutex> lock(mutex_);
        entry->status.packagesDone = i + 1;
        entry->status.bytesDone = before;
        save(lock);
    }
    return Outcome::Done;
}

InstallService::Outcome InstallService::installPackage(const std::shared_ptr<Entry>& entry, uint32_t index,
                                                       uint64_t before, std::string& error,
                                                       bool& alreadyInstalled) {
    std::string path, id;
    InstallTarget target;
    std::shared_ptr<pkg::StreamBuffer> buffer;
    uint64_t streamSize = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        path = entry->status.paths[index];
        id = entry->status.id;
        target = entry->status.target;
        buffer = entry->buffer;
        streamSize = sizeAt(entry->status, index);
    }
    const std::string task = taskId(id, index);
    const std::string name = baseName(path);
    const bool compressed = endsWith(lower(path), ".nsz");
    const std::string journalPath = pkg::installJournalPath(stateDir_, task);

    // From the card, or from the download as it comes.
    pkg::PartedFile file;
    if (!buffer && (!file.open(emu::fromUtf8(path)) || file.size() == 0)) {
        error = "cannot read " + path;
        return Outcome::Failed;
    }
    const uint64_t size = buffer ? streamSize : file.size();
    if (size == 0) {
        error = "empty package " + path;
        if (buffer) buffer->abort(error);
        return Outcome::Failed;
    }

    std::unique_ptr<pkg::InstallBackend> backend = pkg::createInstallBackend(stateDir_, backendTarget(target));
    // For the performance log: of one block, the time the backend took (on the
    // console: the SHA-256, the placeholder writes and the content storage calls).
    uint64_t backendUs = 0;
    const auto timed = [&](uint64_t bytes, auto&& call) {
        if (!perf_on)
            return call();
        const uint64_t at = now_us();
        const bool ok = call();
        const uint64_t took = now_us() - at;
        backendUs += took;
        perf_add(PERF_INSTALL_WRITE, took, bytes);
        return ok;
    };
    auto makeStream = [&] {
        pkg::PackageCallbacks callbacks;
        callbacks.beginFile = [&](const std::string& entryName, uint64_t entrySize) {
            return timed(0, [&] { return backend->beginFile(entryName, entrySize); });
        };
        callbacks.setFileSize = [&](uint64_t entrySize) {
            return timed(0, [&] { return backend->setFileSize(entrySize); });
        };
        callbacks.writeFile = [&](const uint8_t* data, size_t count) {
            return timed(count, [&] { return backend->writeFile(data, count); });
        };
        callbacks.endFile = [&] { return timed(0, [&] { return backend->endFile(); }); };
        callbacks.skipFile = [&](const std::string& entryName) { return backend->shouldSkipFile(entryName); };
        // The whole package's space, from the header of the first piece.
        callbacks.headerParsed = [&](const std::vector<pkg::PackageEntryInfo>& entries) {
            return backend->checkPackageSpace(entries);
        };
        return std::make_unique<pkg::PackageStream>(compressed, std::move(callbacks));
    };
    std::unique_ptr<pkg::PackageStream> stream = makeStream();

    // Where the journal of an earlier run stopped, when it still fits.
    uint64_t offset = 0;
    pkg::InstallJournal journal;
    if (pkg::loadInstallJournal(journalPath, journal) && journal.packageId == path &&
        journal.packageSize == size && journal.compressed == compressed && journal.state.consumed > 0 &&
        journal.state.consumed < size && backend->resumePackage(task, name, journal.backendState)) {
        if (stream->restore(journal.state)) {
            offset = journal.state.consumed;
        } else {
            backend->rollbackPackage();
            stream = makeStream();
        }
    }
    if (offset == 0) {
        std::string cleanError;
        if (!pkg::discardSavedInstall(stateDir_, task, cleanError)) {
            error = cleanError;
            if (buffer) buffer->abort(error);
            return Outcome::Failed;
        }
        if (!backend->beginPackage(task, name)) {
            error = backend->error();
            if (buffer) buffer->abort(error);
            return Outcome::Failed;
        }
    }
    // The download asks for the bytes from here on.
    if (buffer) buffer->begin(index, offset);

    auto fail = [&](const std::string& why) {
        error = !backend->error().empty() ? backend->error() : why;
        backend->rollbackPackage();
        pkg::removeInstallJournal(journalPath);
        if (buffer) buffer->abort(error);
        return Outcome::Failed;
    };
    // Read from the card, or wait for the download, while it may go on.
    const auto stopping = [&] {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!entry->status.waiting && !entry->cancel) {
            entry->status.waiting = true;
            post(InstallEvent{entry->status});
        }
        return entry->cancel || quitting_ || suspended_ > 0;
    };
    pkg::StreamBuffer::Read got = pkg::StreamBuffer::Read::Ok;
    const auto read = [&](uint64_t at, uint8_t* out, size_t count) {
        if (!buffer) return file.read(at, out, count);
        got = buffer->read(index, at, out, count, stopping);
        return got == pkg::StreamBuffer::Read::Ok;
    };
    // At a point the package can go on from. False when there is none here:
    // the journal on the card, if any, is the older point it resumes at.
    uint64_t journaled = offset;
    auto checkpoint = [&] {
        pkg::InstallJournal now;
        now.packageId = path;
        now.packageSize = size;
        now.compressed = compressed;
        if (!stream->checkpoint(now.state) || now.state.consumed == 0) return false;
        if (now.state.consumed <= journaled && journaled > 0) return true;
        now.backendState = backend->checkpointPackage();
        if (now.backendState.empty() || !pkg::saveInstallJournal(journalPath, now)) return false;
        journaled = now.state.consumed;
        return true;
    };

    std::vector<uint8_t> block(kBlock);
    Clock::time_point posted{}, speedAt = Clock::now();
    uint64_t speedBytes = backend->installedBytes(), bps = 0;
    while (offset < size) {
        int delay;
        bool cancel, stop = buffer && buffer->parked();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancel = entry->cancel;
            stop = stop || quitting_ || suspended_ > 0;
            delay = blockDelayMs_;
        }
        if (cancel) {
            backend->rollbackPackage();
            pkg::removeInstallJournal(journalPath);
            if (buffer) buffer->abort("cancelled");
            return Outcome::Cancelled;
        }
        if (stop) {
            checkpoint();
            // Without any journal there is nothing to go on from: start over.
            if (journaled == 0)
                backend->rollbackPackage();
            else
                backend->suspendPackage();
            if (buffer) buffer->end();
            return Outcome::Stopped;
        }

        const size_t count = static_cast<size_t>(std::min<uint64_t>(kBlock, size - offset));
        const uint64_t readAt = perf_on ? now_us() : 0;
        if (!read(offset, block.data(), count)) {
            if (got == pkg::StreamBuffer::Read::Stopped) continue;  // the checks above say which
            return fail(buffer ? buffer->error() : "cannot read " + path);
        }
        const uint64_t streamAt = perf_on ? now_us() : 0;
        backendUs = 0;
        if (!stream->write(block.data(), count)) return fail(stream->error());
        if (perf_on) {
            const uint64_t streamUs = now_us() - streamAt;
            perf_add(PERF_INSTALL_READ, streamAt - readAt, count);
            perf_add(PERF_INSTALL_DECODE, streamUs - std::min(streamUs, backendUs), count);
        }
        offset += count;
        if (journaled == 0 || offset - journaled >= kJournalEvery) checkpoint();
        if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));

        const Clock::time_point now = Clock::now();
        if (now - speedAt >= std::chrono::seconds(1)) {
            const uint64_t written = backend->installedBytes();
            const double seconds = std::chrono::duration<double>(now - speedAt).count();
            bps = static_cast<uint64_t>(static_cast<double>(written - std::min(written, speedBytes)) / seconds);
            speedBytes = written;
            speedAt = now;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        entry->status.bytesDone = before + offset;
        entry->status.writeBps = bps;
        entry->status.waiting = false;
        if ((now - posted >= kProgressEvery || offset == size) && !entry->cancel) {
            posted = now;
            post(InstallEvent{entry->status});
        }
    }

    {
        // The last moment it can be undone: the commit is not interrupted.
        std::lock_guard<std::mutex> lock(mutex_);
        if (entry->cancel) {
            backend->rollbackPackage();
            pkg::removeInstallJournal(journalPath);
            if (buffer) buffer->abort("cancelled");
            return Outcome::Cancelled;
        }
    }
    if (!stream->finish()) return fail(stream->error());
    if (!backend->commitPackage(alreadyInstalled)) return fail("the console refused the package");
    pkg::removeInstallJournal(journalPath);
    return Outcome::Done;
}
