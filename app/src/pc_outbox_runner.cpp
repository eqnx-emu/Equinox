//
//  pc_outbox_runner.cpp
//  Equinox
//

#include "pc_outbox_runner.hpp"

#include "emu/Console.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/RomScan.hpp"
#include "install/stream_buffer.hpp"
#include "install_service.hpp"
#include "pc_saves_service.hpp"

#include <borealis.hpp>
#include <jansson.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;

namespace pcoutbox {

namespace {

constexpr const char* kPrefix = "pcfile:";
// What a package's install may hold in memory ahead of the installer.
constexpr uint64_t kStreamLimit = 32ull * 1024 * 1024;
constexpr auto kWaitStep = std::chrono::milliseconds(50);

struct Params {
    Item item;
    std::vector<std::string> addresses;
};

std::string stringField(const json_t* object, const char* key) {
    const json_t* value = json_object_get(object, key);
    return json_is_string(value) ? json_string_value(value) : std::string();
}

bool parseParams(const std::string& text, Params& out) {
    json_error_t error;
    json_t* root = json_loads(text.c_str(), 0, &error);
    if (!root)
        return false;
    out.item.id = stringField(root, "id");
    out.item.name = stringField(root, "name");
    out.item.kind = stringField(root, "kind");
    out.item.console = stringField(root, "console");
    out.item.sha256 = stringField(root, "sha256");
    const json_t* size = json_object_get(root, "size");
    out.item.size = json_is_integer(size) ? (uint64_t)json_integer_value(size) : 0;
    const json_t* addresses = json_object_get(root, "addresses");
    for (size_t i = 0; json_is_array(addresses) && i < json_array_size(addresses); ++i)
        if (const json_t* a = json_array_get(addresses, i); json_is_string(a))
            out.addresses.push_back(json_string_value(a));
    json_decref(root);
    return validId(out.item.id) && validName(out.item.name) && out.item.size > 0 && !out.addresses.empty();
}

void notify(const std::string& key, const std::string& name) {
    brls::sync([key, name] { brls::Application::notify(brls::getStr(key, name)); });
}

void logSpeed(const Item& item, uint64_t bytes, std::chrono::steady_clock::time_point started) {
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    brls::Logger::info("PC outbox: {} ({} bytes): {} bytes read in {:.1f} s ({:.2f} MB/s)", item.name, item.size,
                       bytes, seconds, seconds > 0 ? bytes / seconds / 1e6 : 0.0);
}

// What the PC hears when a file does not come.
std::string why(Fetch fetch) {
    switch (fetch) {
    case Fetch::Changed:
        return "the file changed on the PC after it was queued";
    case Fetch::Failed:
        return "the file did not arrive whole after " + std::to_string(kTries) + " tries";
    default:
        return "";
    }
}

// `path`, or "<stem> (2)<ext>"... when another file is there.
fs::path freeName(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec))
        return path;
    const fs::path stem = path.stem(), ext = path.extension(), dir = path.parent_path();
    for (int n = 2; n < 1000; ++n) {
        fs::path next = dir / stem;
        next += emu::fromUtf8(" (" + std::to_string(n) + ")");
        next += ext;
        if (!fs::exists(next, ec))
            return next;
    }
    return {};
}

emu::DlResult runRom(const Item& item, int failures, pcsaves::Link& link, DlContext& context) {
    const emu::Console* console = emu::findConsole(item.console);
    if (!console) {
        report(link, item.id, false, "this console has no " + item.console);
        return emu::DlResult::Invalid;
    }
    const emu::ConsolePaths paths = emu::pathsFor(*console);
    emu::ensureFolders(paths);
    const fs::path target = emu::fromUtf8(paths.roms + "/" + item.name);
    std::error_code ec;
    // Sent again after its answer was lost: it is here already.
    if (fs::exists(target, ec) && pcsaves::sha256File(emu::toUtf8(target), context.stop.get()) == item.sha256) {
        report(link, item.id, true, "");
        return emu::DlResult::Done;
    }
    if (context.stop->load())
        return emu::DlResult::Cancelled;

    const std::string part = partPath(paths.roms, item.name, item.id);
    const auto started = std::chrono::steady_clock::now();
    uint64_t bytes = 0;
    const Fetch got = fetch(
        link, item.id, item.size, item.sha256, part, context.stop.get(),
        [&context, size = item.size](uint64_t done) { context.progress((float)done / (float)size); }, &bytes);
    logSpeed(item, bytes, started);

    switch (nextAfter(got, failures)) {
    case Next::Go:
        break;
    case Next::Stop:
        if (context.abandoned()) {
            fs::remove(emu::fromUtf8(part), ec);
            report(link, item.id, false, "cancelled on the console");
        }
        return emu::DlResult::Cancelled;
    case Next::Drop:
        fs::remove(emu::fromUtf8(part), ec);
        return emu::DlResult::Gone;
    case Next::Pause:
        return emu::DlResult::Disk;  // only the card pauses the downloads
    case Next::Wait:
        return emu::DlResult::Later;  // the PC is away or busy: not a try
    case Next::Retry:
        // The PC's error: again later, from what the part holds.
        brls::Logger::warning("PC outbox: {}: try {} of {} failed", item.name, failures + 1, kTries);
        return emu::DlResult::Transient;
    case Next::GiveUp:
        fs::remove(emu::fromUtf8(part), ec);
        report(link, item.id, false, why(got));
        return emu::DlResult::Invalid;
    }

    const fs::path place = freeName(target);
    if (place.empty())
        return emu::DlResult::Disk;
    fs::rename(emu::fromUtf8(part), place, ec);
    if (ec) {
        brls::Logger::error("PC outbox: {} not moved into place: {}", item.name, ec.message());
        return emu::DlResult::Disk;
    }
    const int count = emu::readRomCount(paths);
    if (count >= 0 && emu::romNameMatches(emu::toUtf8(place.filename()), *console))
        emu::writeRomCount(paths, count + 1);
    report(link, item.id, true, "");
    notify("downloads/pc_received", emu::toUtf8(place.filename()));
    return emu::DlResult::Done;
}

#if defined(__SWITCH__)

// The packages being installed, by item id: kept across pauses of their task
// so the installer goes on from where it stopped.
std::mutex sessionsMutex;
std::map<std::string, std::shared_ptr<pkg::StreamBuffer>> sessions;

std::shared_ptr<pkg::StreamBuffer> session(const std::string& id) {
    std::lock_guard<std::mutex> lock(sessionsMutex);
    const auto found = sessions.find(id);
    return found == sessions.end() ? nullptr : found->second;
}

void endSession(const std::string& id) {
    std::lock_guard<std::mutex> lock(sessionsMutex);
    sessions.erase(id);
}

emu::DlResult runPackage(const Item& item, int failures, pcsaves::Link& link, DlContext& context) {
    InstallService& installs = InstallService::instance();
    const std::string installId = "pc:" + item.id;
    InstallStatus status;
    if (installs.find(installId, status) && status.streamed && status.state == InstallState::Done) {
        endSession(item.id);
        report(link, item.id, true, "");
        return emu::DlResult::Done;
    }

    std::shared_ptr<pkg::StreamBuffer> buffer = session(item.id);
    if (!buffer) {
        // After a restart an earlier run may have installed part of it: only
        // the rest needs room.
        uint64_t free = 0;
        const uint64_t left = leftToInstall(item.size, installs.installedBytes(installId));
        if (installs.freeSpace(InstallTarget::SdCard, free) && free < left) {
            installs.remove(installId);  // and what the Interrupted one left
            report(link, item.id, false, "not enough free space on the console's SD card");
            return emu::DlResult::Invalid;
        }
        buffer = std::make_shared<pkg::StreamBuffer>(std::vector<pkg::StreamBuffer::Package>{{0, item.size}},
                                                     kStreamLimit);
        if (!installs.submitStream(installId, item.name, {installId + "/" + item.name}, {item.size},
                                   InstallTarget::SdCard, buffer))
            return emu::DlResult::Later;  // an install of it is not over yet
        std::lock_guard<std::mutex> lock(sessionsMutex);
        sessions[item.id] = buffer;
    }
    buffer->park(false);

    const auto started = std::chrono::steady_clock::now();
    uint64_t bytes = 0, offset = 0;
    uint32_t opened = UINT32_MAX;
    std::string data;
    // Stopped (a stream, a pause, an error): the installer parks at its journal,
    // and what memory holds goes; the next run asks for it again from there.
    auto release = [&] {
        buffer->park(true);
        buffer->dropHeld();
        std::string().swap(data);
    };
    auto fail = [&](const std::string& message, emu::DlResult result) {
        release();
        logSpeed(item, bytes, started);
        if (result == emu::DlResult::Invalid || result == emu::DlResult::Gone) {
            installs.remove(installId);
            endSession(item.id);
            if (result == emu::DlResult::Invalid)
                report(link, item.id, false, message);
        }
        return result;
    };
    while (true) {
        if (context.stop->load()) {
            if (context.abandoned()) {
                // Cancelled in Downloads: what it installed goes too.
                fail("cancelled on the console", emu::DlResult::Invalid);
                return emu::DlResult::Cancelled;
            }
            release();
            logSpeed(item, bytes, started);
            return emu::DlResult::Cancelled;
        }
        if (const std::string error = buffer->error(); !error.empty())
            return fail(error == "cancelled" ? "the install was cancelled on the console" : error,
                        emu::DlResult::Invalid);
        if (!installs.find(installId, status))
            return fail("the install was cancelled on the console", emu::DlResult::Invalid);
        if (status.state == InstallState::Done) {
            logSpeed(item, bytes, started);
            endSession(item.id);
            report(link, item.id, true, "");
            notify("downloads/pc_installed", item.name);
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
            offset = start.package > 0 ? item.size : start.position;
        }
        const uint64_t until = std::min(item.size, offset + kChunk);
        if (offset >= item.size || !buffer->wants(offset, until)) {
            std::this_thread::sleep_for(kWaitStep);
            continue;
        }
        const Fetch got = read(link, item.id, offset, item.size, data);
        switch (nextAfter(got, failures)) {
        case Next::Go:
            break;
        case Next::Drop:
            return fail("", emu::DlResult::Gone);
        case Next::GiveUp:
            return fail(why(got), emu::DlResult::Invalid);
        case Next::Retry:
            brls::Logger::warning("PC outbox: {}: try {} of {} failed", item.name, failures + 1, kTries);
            return fail("", emu::DlResult::Transient);  // the PC erred: a try, later from here
        default:
            return fail("", emu::DlResult::Later);  // the PC went or is busy: later, from here
        }
        if (!buffer->put(0, offset, (const uint8_t*)data.data(), data.size()))
            continue;  // its error is seen above
        offset += data.size();
        bytes += data.size();
        context.progress((float)offset / (float)item.size);
    }
}

#else

emu::DlResult runPackage(const Item& item, int, pcsaves::Link& link, DlContext&) {
    report(link, item.id, false, "packages install on a Nintendo Switch only");
    return emu::DlResult::Invalid;
}

#endif

}  // namespace

std::string taskId(const std::string& itemId) { return kPrefix + itemId; }

std::string itemIdOf(const std::string& taskId) {
    const std::string prefix = kPrefix;
    if (taskId.rfind(prefix, 0) != 0)
        return "";
    const std::string id = taskId.substr(prefix.size());
    return validId(id) ? id : "";
}

emu::DlTask task(const Item& item, const std::vector<std::string>& addresses) {
    emu::DlTask task;
    task.id = taskId(item.id);
    task.kind = emu::DlKind::PcFile;
    task.priority = emu::DlPriority::Large;
    task.group = item.package() ? "switch" : item.console;
    task.hosts = {"pc:" + (addresses.empty() ? std::string() : addresses.front())};
    task.resumable = true;

    json_t* params = json_object();
    json_object_set_new(params, "id", json_string(item.id.c_str()));
    json_object_set_new(params, "name", json_string(item.name.c_str()));
    json_object_set_new(params, "size", json_integer((json_int_t)item.size));
    json_object_set_new(params, "kind", json_string(item.kind.c_str()));
    json_object_set_new(params, "console", json_string(item.console.c_str()));
    json_object_set_new(params, "sha256", json_string(item.sha256.c_str()));
    json_t* list = json_array();
    for (const std::string& address : addresses)
        json_array_append_new(list, json_string(address.c_str()));
    json_object_set_new(params, "addresses", list);
    if (char* text = json_dumps(params, JSON_COMPACT)) {
        task.params = text;
        free(text);
    }
    json_decref(params);
    return task;
}

std::vector<Target> targets() {
    std::vector<Target> out;
    for (const emu::Console& console : emu::consoles())
        out.push_back({console.slug, console.name, console.extensions});
    return out;
}

void cancelled(const std::string& id) {
#if defined(__SWITCH__)
    // While its task runs, the runner does this itself.
    if (!DownloadService::instance().active(taskId(id))) {
        InstallService::instance().remove("pc:" + id);
        endSession(id);
    }
#else
    (void)id;
#endif
}

emu::DlResult run(const emu::DlTask& task, DlContext& context) {
    Params params;
    if (!parseParams(task.params, params))
        return emu::DlResult::Invalid;
    std::unique_ptr<pcsaves::Link> link = PcSavesService::connect(params.addresses, context.stop.get());
    if (!link)
        return context.stop->load() ? emu::DlResult::Cancelled : emu::DlResult::Later;  // the PC is off
    return params.item.package() ? runPackage(params.item, task.failures, *link, context)
                                 : runRom(params.item, task.failures, *link, context);
}

}  // namespace pcoutbox
