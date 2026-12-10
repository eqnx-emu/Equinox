//
//  library_files_runner.cpp
//  Equinox
//

#include "library_files_runner.hpp"

#include "HttpDownload.hpp"
#include "PcOutbox.hpp"
#include "install/stream_buffer.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryFilesFetch.hpp"
#include "install_service.hpp"

#include <borealis.hpp>
#include <jansson.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace library::files {

namespace {

constexpr const char* kPrefix = "libfile:";
// What a package's install may hold in memory ahead of the installer.
constexpr uint64_t kStreamLimit = 32ull * 1024 * 1024;
// What one Range request asks for at most; the server may give less.
constexpr uint64_t kChunk = 4ull * 1024 * 1024;
constexpr long kReadTimeoutSec = 60;
constexpr int kTries = 3;
constexpr auto kWaitStep = std::chrono::milliseconds(50);

// What the queue keeps: the id of the source, never its address (user and password
// are not written there). The address is read again from the source when the task runs.
struct Params {
    std::string source;
    std::string name;
    uint64_t size = 0;
};

std::string keyOf(const std::string& source, const std::string& name) {
    return cacheName(source + "\n" + name);
}

std::string stringField(const json_t* object, const char* key) {
    const json_t* value = json_object_get(object, key);
    return json_is_string(value) ? json_string_value(value) : std::string();
}

// A plain file name: no folders, no control characters.
bool validFileName(const std::string& name) {
    if (name.empty() || name.size() > 200 || name == "." || name == "..")
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\')
            return false;
    return true;
}

bool parseParams(const std::string& text, Params& out) {
    json_error_t error;
    json_t* root = json_loads(text.c_str(), 0, &error);
    if (!root)
        return false;
    out.source = stringField(root, "source");
    out.name = stringField(root, "name");
    const json_t* size = json_object_get(root, "size");
    out.size = json_is_integer(size) ? (uint64_t)json_integer_value(size) : 0;
    json_decref(root);
    return !out.source.empty() && validFileName(out.name) && out.size > 0;
}

// What one Range request came back as.
enum class Answer {
    Ok,         // 206 with the bytes asked for
    Stopped,    // the user or the system stopped the task
    Gone,       // 404, 410: the source no longer has the file
    Offline,    // no answer, or the transfer broke: the source or the network is away
    Busy,       // 429, 503: asked to wait
    Server,     // 5xx other: the source's error
    Short,      // 206 with other bytes than asked for
    NoRanges,   // 200: the whole file, not the part asked for
    WrongSize,  // 416: the file is not the size the index gives
    Refused,    // 401, 403: the address or its password is refused
    Other,      // any other answer
};

// Reads bytes [offset, offset + kChunk) of `url` into `data`. `status`
// receives the HTTP status. A body that runs past the part asked for is cut
// off, so a server that ignores Range cannot fill memory with the whole file.
Answer readRange(HttpConnection& connection, const std::string& url, uint64_t offset, uint64_t size,
                 const std::atomic<bool>& stop, std::string& data, long& status) {
    const uint64_t until = std::min(size, offset + kChunk);
    const uint64_t wanted = until - offset;
    std::string error;
    data.clear();
    status = 0;
    const Progress keepInPart = [&stop, wanted](uint64_t done, uint64_t) {
        return !stop.load() && done <= wanted;
    };
    const bool ok = httpGetToString(url, data, kReadTimeoutSec, keepInPart, error, status,
                                    {rangeHeader(offset, until)}, &connection);
    if (stop.load())
        return Answer::Stopped;
    if (status == 200)
        return Answer::NoRanges;
    if (status == 206) {
        if (!ok && data.size() > wanted)
            return Answer::Short;  // more than asked for: cut off above
        if (!ok)
            return Answer::Offline;  // the transfer broke on the way
        if (data.size() != wanted)
            return Answer::Short;
        return Answer::Ok;
    }
    data.clear();
    if (status == 0)
        return Answer::Offline;
    if (status == 401 || status == 403)
        return Answer::Refused;
    if (status == 404 || status == 410)
        return Answer::Gone;
    if (status == 416)
        return Answer::WrongSize;
    if (status == 429 || status == 503)
        return Answer::Busy;
    if (status >= 500)
        return Answer::Server;
    return Answer::Other;
}

// What a run does after a read: go on, stop, drop the file, wait for the
// server, try again (a try is counted), or give up on the file.
enum class Then { Go, Stop, Drop, Wait, Retry, GiveUp };

Then after(Answer answer, int failures) {
    switch (answer) {
    case Answer::Ok:
        return Then::Go;
    case Answer::Stopped:
        return Then::Stop;
    case Answer::Gone:
        return Then::Drop;
    case Answer::Offline:
    case Answer::Busy:
        return Then::Wait;  // the server or the network is away: no blame on the file
    case Answer::Server:
    case Answer::Short:
        return failures + 1 >= kTries ? Then::GiveUp : Then::Retry;
    case Answer::NoRanges:
    case Answer::WrongSize:
    case Answer::Refused:
    case Answer::Other:
        return Then::GiveUp;
    }
    return Then::GiveUp;
}

// What the user hears when a file does not come from its source.
std::string why(Answer answer) {
    switch (answer) {
    case Answer::NoRanges:
        return "the source sends the whole file, not the part asked for";
    case Answer::WrongSize:
        return "the file is not the size its index gives";
    case Answer::Refused:
        return "the source refused the address or its password";
    case Answer::Short:
    case Answer::Server:
        return "the file did not arrive whole after " + std::to_string(kTries) + " tries";
    default:
        return "the source answered with an error";
    }
}

void notifyFailed(const std::string& name, const std::string& message) {
    brls::sync([name, message] {
        brls::Application::notify(brls::getStr("downloads/source_failed", name, message));
    });
}

// The packages being installed, by file key: kept across pauses of their task
// so the installer goes on from where it stopped.
std::mutex sessionsMutex;
std::map<std::string, std::shared_ptr<pkg::StreamBuffer>> sessions;

std::shared_ptr<pkg::StreamBuffer> session(const std::string& key) {
    std::lock_guard<std::mutex> lock(sessionsMutex);
    const auto found = sessions.find(key);
    return found == sessions.end() ? nullptr : found->second;
}

void endSession(const std::string& key) {
    std::lock_guard<std::mutex> lock(sessionsMutex);
    sessions.erase(key);
}

#if defined(__SWITCH__)

void logSpeed(const std::string& name, uint64_t bytes, std::chrono::steady_clock::time_point started) {
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    brls::Logger::info("Library source: {} ({} bytes read in {:.1f} s, {:.2f} MB/s)", name, bytes, seconds,
                       seconds > 0 ? bytes / seconds / 1e6 : 0.0);
}

// The address of a file from the sources kept now, read from their cache (no network).
// False, with the reason, when its source was removed or no longer lists the file.
bool resolveFile(const Params& params, std::string& url, std::string& error) {
    const std::string folder = library::folder();
    Sources sources;
    loadSources(folder + "/cache/file_sources.json", sources);
    std::vector<std::string> roots;
    for (const std::string& address : sources.urls)
        if (sourceIdOf(address) == params.source)
            roots.push_back(address);
    if (roots.empty()) {
        error = "the source was removed: add it again in Options > File sources";
        return false;
    }
    const Matches listed = collect(roots, [&folder](const std::string& address, std::string& json) {
        return loadIndex(folder, address, false, nullptr, json);
    });
    for (const IndexFile& file : listed.all()) {
        if (file.source != params.source || file.name != params.name)
            continue;
        if (file.size != params.size) {
            error = "the file changed in its source: queue it again";
            return false;
        }
        url = file.url;
        return true;
    }
    error = "the source no longer lists this file";
    return false;
}

emu::DlResult runPackage(const Params& params, const std::string& url, int failures, DlContext& context) {
    InstallService& installs = InstallService::instance();
    const std::string key = keyOf(params.source, params.name);
    const std::string installId = "lib:" + key;
    InstallStatus status;
    if (installs.find(installId, status) && status.streamed && status.state == InstallState::Done) {
        endSession(key);
        return emu::DlResult::Done;
    }

    std::shared_ptr<pkg::StreamBuffer> buffer = session(key);
    if (!buffer) {
        // After a restart an earlier run may have installed part of it: only
        // the rest needs room.
        uint64_t free = 0;
        const uint64_t left = pcoutbox::leftToInstall(params.size, installs.installedBytes(installId));
        if (installs.freeSpace(InstallTarget::SdCard, free) && free < left) {
            installs.remove(installId);  // and what the Interrupted one left
            notifyFailed(params.name, "not enough free space on the console's SD card");
            return emu::DlResult::Invalid;
        }
        buffer = std::make_shared<pkg::StreamBuffer>(std::vector<pkg::StreamBuffer::Package>{{0, params.size}},
                                                     kStreamLimit);
        if (!installs.submitStream(installId, params.name, {installId + "/" + params.name}, {params.size},
                                   InstallTarget::SdCard, buffer))
            return emu::DlResult::Later;  // an install of it is not over yet
        std::lock_guard<std::mutex> lock(sessionsMutex);
        sessions[key] = buffer;
    }
    buffer->park(false);

    const auto started = std::chrono::steady_clock::now();
    uint64_t bytes = 0, offset = 0;
    uint32_t opened = UINT32_MAX;
    std::string data;
    HttpConnection connection;  // kept for this run's requests, closed with it
    // Stopped (a stream, a pause, an error): the installer parks at its journal,
    // and what memory holds goes; the next run asks for it again from there.
    auto release = [&] {
        buffer->park(true);
        buffer->dropHeld();
        std::string().swap(data);
    };
    auto fail = [&](const std::string& message, emu::DlResult result) {
        release();
        logSpeed(params.name, bytes, started);
        if (result == emu::DlResult::Invalid || result == emu::DlResult::Gone) {
            installs.remove(installId);
            endSession(key);
            if (result == emu::DlResult::Invalid && !message.empty())
                notifyFailed(params.name, message);
        }
        return result;
    };
    while (true) {
        if (context.stop->load()) {
            if (context.abandoned()) {
                // Cancelled in Downloads: what it installed goes too.
                fail("", emu::DlResult::Invalid);
                return emu::DlResult::Cancelled;
            }
            release();
            logSpeed(params.name, bytes, started);
            return emu::DlResult::Cancelled;
        }
        if (const std::string error = buffer->error(); !error.empty())
            return fail(error == "cancelled" ? "the install was cancelled on the console" : error,
                        emu::DlResult::Invalid);
        if (!installs.find(installId, status))
            return fail("the install was cancelled on the console", emu::DlResult::Invalid);
        if (status.state == InstallState::Done) {
            logSpeed(params.name, bytes, started);
            endSession(key);
            context.progress(1.0f);
            return emu::DlResult::Done;
        }
        if (status.state == InstallState::Failed)
            return fail(status.error.empty() ? "the install failed" : status.error, emu::DlResult::Invalid);
        if (!buffer->begun()) {
            std::this_thread::sleep_for(kWaitStep);
            continue;
        }
        if (buffer->starts() != opened) {
            // The installer began again (after a pause, or from its journal):
            // from where it stands.
            const pkg::StreamBuffer::Start start = buffer->reopen();
            opened = start.starts;
            offset = start.package > 0 ? params.size : start.position;
        }
        const uint64_t until = std::min(params.size, offset + kChunk);
        if (offset >= params.size || !buffer->wants(offset, until)) {
            std::this_thread::sleep_for(kWaitStep);
            continue;
        }
        long httpStatus = 0;
        const Answer answer = readRange(connection, url, offset, params.size, *context.stop, data, httpStatus);
        switch (after(answer, failures)) {
        case Then::Go:
            break;
        case Then::Stop:
            if (context.abandoned())
                return fail("", emu::DlResult::Invalid);
            release();
            logSpeed(params.name, bytes, started);
            return emu::DlResult::Cancelled;
        case Then::Drop:
            return fail("", emu::DlResult::Gone);
        case Then::GiveUp:
            return fail(why(answer), emu::DlResult::Invalid);
        case Then::Retry:
            brls::Logger::warning("Library source: {}: try {} of {} failed", params.name, failures + 1, kTries);
            return fail("", emu::DlResult::Transient);  // the server erred: a try, later from here
        case Then::Wait:
            return fail("", emu::DlResult::Later);  // the server or the network is away: later, from here
        }
        if (!buffer->put(0, offset, (const uint8_t*)data.data(), data.size()))
            continue;  // its error is seen above
        offset += data.size();
        bytes += data.size();
        context.progress((float)offset / (float)params.size);
    }
}

#endif

}  // namespace

std::string taskId(const std::string& source, const std::string& name) { return kPrefix + keyOf(source, name); }

emu::DlTask task(const IndexFile& file) {
    emu::DlTask task;
    task.id = taskId(file.source, file.name);
    task.kind = emu::DlKind::LibraryFile;
    task.priority = emu::DlPriority::Large;
    task.group = "switch";  // a package: the console's own, as the PC's are
    task.hosts = {hostOf(file.url)};
    task.resumable = true;

    json_t* params = json_object();
    json_object_set_new(params, "source", json_string(file.source.c_str()));
    json_object_set_new(params, "name", json_string(file.name.c_str()));
    json_object_set_new(params, "size", json_integer((json_int_t)file.size));
    if (char* text = json_dumps(params, JSON_COMPACT)) {
        task.params = text;
        free(text);
    }
    json_decref(params);
    return task;
}

void cancelled(const std::string& source, const std::string& name) {
#if defined(__SWITCH__)
    // While its task runs, the runner does this itself.
    const std::string key = keyOf(source, name);
    if (!DownloadService::instance().active(taskId(source, name))) {
        InstallService::instance().remove("lib:" + key);
        endSession(key);
    }
#else
    (void)source;
    (void)name;
#endif
}

emu::DlResult run(const emu::DlTask& task, DlContext& context) {
    Params params;
    if (!parseParams(task.params, params))
        return emu::DlResult::Invalid;
#if defined(__SWITCH__)
    std::string url, error;
    if (!resolveFile(params, url, error)) {
        notifyFailed(params.name, error);
        return emu::DlResult::Invalid;
    }
    return runPackage(params, url, task.failures, context);
#else
    (void)context;
    brls::Logger::warning("Library source: packages install on a Nintendo Switch only");
    return emu::DlResult::Invalid;
#endif
}

}  // namespace library::files
