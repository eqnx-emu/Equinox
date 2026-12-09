//
//  pc_saves_service.cpp
//  Equinox
//

#include "pc_saves_service.hpp"

#include "Settings.hpp"
#include "client.h"
#include "emu/Console.hpp"
#include "download_service.hpp"
#include "errors.h"
#include "pc_outbox_runner.hpp"

#include <borealis.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <memory>

namespace {

// Each request: a chunk of 4 MiB on a slow Wi-Fi still fits.
constexpr long kRequestTimeout = 60;
// How often the PCs are asked for what they send.
constexpr size_t kOutboxEvery = 60 * 1000;

class HostLink : public pcsaves::Link {
  public:
    HostLink(std::string address, unsigned short port, const std::atomic<bool>* cancel)
        : address_(std::move(address)), port_(port), cancel_(cancel) {}

    pcsaves::Reply get(const std::string& action, const std::string& query) override {
        return exchange(action, query, nullptr);
    }
    pcsaves::Reply post(const std::string& action, const std::string& query, const std::string& body) override {
        return exchange(action, query, &body);
    }
    const std::string& address() const { return address_; }

  private:
    pcsaves::Reply exchange(const std::string& action, const std::string& query, const std::string* body) {
        pcsaves::Reply reply;
        long status = 0;
        if (gs_files_request(address_, port_, action, query, body, kRequestTimeout, &status, &reply.body,
                             &reply.total, cancel_) == GS_OK)
            reply.status = (int)status;
        return reply;
    }

    std::string address_;
    unsigned short port_;
    const std::atomic<bool>* cancel_;
};

// The PC to talk to: the chosen one, or the first paired Solstice with the
// file channel. *why says what went wrong when there is none.
std::unique_ptr<HostLink> findHost(const std::vector<Host>& hosts, const std::string& preferred,
                                   const std::atomic<bool>* cancel, pcsaves::Caps& caps, pcsaves::Outcome* why) {
    *why = pcsaves::Outcome::Unreachable;
    for (const Host& host : hosts) {
        if (!preferred.empty() && !host.has_address(preferred))
            continue;
        for (const std::string& address : host.connection_addresses()) {
            if (cancel->load()) {
                *why = pcsaves::Outcome::Cancelled;
                return nullptr;
            }
            SERVER_DATA server;
            if (gs_init(&server, address) != GS_OK || !server.paired)
                continue;
            auto link = std::make_unique<HostLink>(address, server.httpsPort, cancel);
            const pcsaves::Outcome outcome = pcsaves::caps(*link, caps);
            if (outcome == pcsaves::Outcome::Done)
                return link;
            if (outcome == pcsaves::Outcome::Busy || *why == pcsaves::Outcome::Unreachable)
                *why = outcome;
            break;  // the same PC by its other address says the same
        }
    }
    return nullptr;
}

std::vector<std::string> kindsNow() {
    std::vector<std::string> kinds;
    if (Settings::instance().pc_backup_saves())
        kinds.push_back(pcsaves::kSaves);
    if (Settings::instance().pc_backup_states())
        kinds.push_back(pcsaves::kStates);
    return kinds;
}

int64_t now() { return (int64_t)std::time(nullptr); }

brls::RepeatingTimer* outboxTimer = nullptr;

}  // namespace

std::unique_ptr<pcsaves::Link> PcSavesService::connect(const std::vector<std::string>& addresses,
                                                       const std::atomic<bool>* cancel) {
    for (const std::string& address : addresses) {
        if (cancel && cancel->load())
            return nullptr;
        SERVER_DATA server;
        if (gs_init(&server, address) == GS_OK && server.paired)
            return std::make_unique<HostLink>(address, server.httpsPort, cancel);
    }
    return nullptr;
}

PcSavesService& PcSavesService::instance() {
    static PcSavesService service;
    return service;
}

void PcSavesService::start() {
    if (thread_.joinable())
        return;
    thread_ = std::thread([this] { loop(); });
    // What the user cancelled in Downloads is not taken again from the PC.
    DownloadService::instance().subscribe([this](const DlEvent& event) {
        if (event.result != emu::DlResult::Cancelled)
            return;
        const std::string id = pcoutbox::itemIdOf(event.id);
        if (id.empty())
            return;
        pcoutbox::cancelled(id);
        std::lock_guard<std::mutex> lock(mutex_);
        cancelledFiles_.insert(id);
    });
    if (!outboxTimer) {
        // One timer for the app's life: Home and a stream start and stop it.
        outboxTimer = new brls::RepeatingTimer();
        outboxTimer->setCallback([this] { checkOutbox(); });
        outboxTimer->setPeriod(kOutboxEvery);
    }
    updateOutboxTimer();
    // A backup stopped last time (a stream, a game, the app closed) goes on.
    const pcsaves::Pending pending = pcsaves::readPending(pcsaves::pendingPath(emu::kDataRoot));
    if (pending.empty())
        return;
    Job job = makeJob();
    if (job.kinds.empty() || job.hosts.empty())
        return;  // nothing to send it to now: it keeps waiting in the file
    brls::Logger::info("PC saves: a stopped backup goes on ({})",
                       pending.all ? std::string("all") : std::to_string(pending.consoles.size()));
    job.all = pending.all;
    job.consoles = pending.consoles;
    enqueue(std::move(job));
}

void PcSavesService::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
    }
    if (outboxTimer) {
        outboxTimer->stop();
        delete outboxTimer;
        outboxTimer = nullptr;
    }
    cancel_ = true;
    wake_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

PcSavesService::Job PcSavesService::makeJob() const {
    Job job;
    job.hosts = Settings::instance().hosts();
    job.preferred = Settings::instance().pc_backup_host();
    job.kinds = kindsNow();
    return job;
}

void PcSavesService::enqueue(Job job) {
    if (job.hosts.empty()) {
        if (job.run)
            job.run(nullptr, pcsaves::Outcome::Unreachable, &cancel_);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (job.kind == Job::Kind::Backup) {
            // One waiting backup of everything covers the rest.
            for (Job& waiting : queue_) {
                if (waiting.kind != Job::Kind::Backup)
                    continue;
                if (waiting.all)
                    return;
                if (job.all) {
                    waiting = std::move(job);
                    return;
                }
                for (const std::string& slug : job.consoles)
                    if (std::find(waiting.consoles.begin(), waiting.consoles.end(), slug) == waiting.consoles.end())
                        waiting.consoles.push_back(slug);
                return;
            }
        }
        queue_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void PcSavesService::backupConsole(const std::string& slug) {
    Job job = makeJob();
    if (job.kinds.empty() || !pcsaves::validConsole(slug))
        return;
    job.consoles = {slug};
    enqueue(std::move(job));
}

void PcSavesService::backupAll(bool manual) {
    Job job = makeJob();
    if (job.kinds.empty())
        return;
    if (manual) {
        // Asked for: it says so even when there is no PC to go to.
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = true;
        status_.done = status_.total = 0;
    }
    touch();
    job.all = true;
    if (job.hosts.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = false;
        status_.hasLast = true;
        status_.last = pcsaves::Result{pcsaves::Outcome::Unreachable};
        touch();
        return;
    }
    enqueue(std::move(job));
}

void PcSavesService::backupIfDue() {
    if (pcsaves::due(Settings::instance().pc_backup_last(), now()))
        backupAll(false);
}

void PcSavesService::list(const std::string& kind, const std::string& console, ListDone done) {
    Job job = makeJob();
    job.kind = Job::Kind::Request;
    job.run = [kind, console, done](pcsaves::Link* link, pcsaves::Outcome why, const std::atomic<bool>*) {
        std::vector<pcsaves::Entry> files;
        const pcsaves::Outcome outcome = link ? pcsaves::list(*link, kind, console, files) : why;
        brls::sync([done, outcome, files] { done(outcome, files); });
    };
    enqueue(std::move(job));
}

void PcSavesService::versions(const std::string& kind, const std::string& console, const std::string& path,
                              VersionsDone done) {
    Job job = makeJob();
    job.kind = Job::Kind::Request;
    job.run = [kind, console, path, done](pcsaves::Link* link, pcsaves::Outcome why, const std::atomic<bool>*) {
        std::vector<pcsaves::Version> found;
        const pcsaves::Outcome outcome = link ? pcsaves::versions(*link, kind, console, path, found) : why;
        brls::sync([done, outcome, found] { done(outcome, found); });
    };
    enqueue(std::move(job));
}

void PcSavesService::restore(Restore what, std::function<void(pcsaves::Outcome, int)> done) {
    Job job = makeJob();
    job.kind = Job::Kind::Request;
    const std::string stamp = pcsaves::stamp(std::time(nullptr));
    job.run = [what, done, stamp](pcsaves::Link* link, pcsaves::Outcome why, const std::atomic<bool>* cancel) {
        int restored = 0;
        pcsaves::Outcome outcome = link ? pcsaves::Outcome::Done : why;
        for (size_t i = 0; link && i < what.files.size(); ++i) {
            const pcsaves::Entry& file = what.files[i];
            // The current file's sha, or the version's one the host sent.
            const std::string sha = file.sha256;
            outcome = pcsaves::restore(*link, emu::kDataRoot, what.kind, what.console, file.path, what.version, sha,
                                       stamp, cancel);
            if (outcome != pcsaves::Outcome::Done)
                break;
            ++restored;
        }
        brls::Logger::info("PC saves: restored {} of {} file(s) of {}/{}", restored, what.files.size(), what.kind,
                           what.console);
        brls::sync([done, outcome, restored] { done(outcome, restored); });
    };
    enqueue(std::move(job));
}

void PcSavesService::setHomeShown(std::function<bool()> shown) {
    homeShown_ = std::move(shown);
    updateOutboxTimer();
}

void PcSavesService::setOnlineHosts(std::vector<Host> hosts) {
    const bool someCame = hosts.size() > onlineHosts_.size();
    onlineHosts_ = std::move(hosts);
    updateOutboxTimer();
    if (someCame && suspended_ == 0)
        checkOutbox();  // a PC just came on: no need to wait a minute
}

void PcSavesService::updateOutboxTimer() {
    if (!outboxTimer)
        return;
    bool quit = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit = quit_;
    }
    const bool wanted = !quit && homeShown_ && suspended_ == 0 && !onlineHosts_.empty();
    if (!wanted) {
        outboxTimer->stop();
        return;
    }
    if (outboxTimer->isRunning())
        return;
    outboxTimer->start();
    if (now() - lastOutboxCheck_ >= (int64_t)(kOutboxEvery / 1000))
        checkOutbox();
}

void PcSavesService::checkOutbox() {
    if (suspended_ > 0 || !homeShown_ || !homeShown_())
        return;
    Job job;
    job.kind = Job::Kind::Outbox;
    const int64_t at = now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Host& host : onlineHosts_) {
            const auto skip = outboxSkip_.find(host.preferred_address());
            if (skip == outboxSkip_.end() || skip->second <= at)
                job.hosts.push_back(host);
        }
    }
    if (job.hosts.empty())
        return;
    lastOutboxCheck_ = at;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Job& waiting : queue_)
            if (waiting.kind == Job::Kind::Outbox)
                return;
        queue_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void PcSavesService::runOutbox(const Job& job) {
    const std::vector<pcoutbox::Target> targets = pcoutbox::targets();
    const std::string consoles = pcoutbox::consolesBody(targets);
    std::vector<emu::DlTask> tasks;
    for (const Host& host : job.hosts) {
        const std::vector<std::string> addresses = host.connection_addresses();
        pcoutbox::Probe probe = pcoutbox::Probe::Offline;
        for (size_t i = 0; i < addresses.size(); ++i) {
            if (cancel_.load())
                return;
            SERVER_DATA server;
            if (gs_init(&server, addresses[i]) != GS_OK || !server.paired)
                continue;
            if (cancel_.load())
                return;
            HostLink link(addresses[i], server.httpsPort, &cancel_);
            pcsaves::Caps caps;
            const pcsaves::Reply reply = link.get("files/caps", "");
            const pcsaves::Outcome answered = pcsaves::outcomeOf(reply);
            if (answered == pcsaves::Outcome::Done)
                pcsaves::parseCaps(reply.body, caps);
            if (!caps.outbox) {
                // Busy streams now; any other answer is a PC without an outbox.
                probe = answered == pcsaves::Outcome::Busy || answered == pcsaves::Outcome::Unreachable
                            ? pcoutbox::Probe::Busy
                            : pcoutbox::Probe::NoOutbox;
                break;
            }
            probe = pcoutbox::Probe::Outbox;
            link.post("outbox/consoles", "", consoles);
            const pcsaves::Reply listed = link.get("outbox", "");
            if (pcsaves::outcomeOf(listed) != pcsaves::Outcome::Done)
                break;
            // The address that answered first, then the others.
            std::vector<std::string> order{addresses[i]};
            for (size_t k = 0; k < addresses.size(); ++k)
                if (k != i)
                    order.push_back(addresses[k]);
            for (const pcoutbox::Item& item : pcoutbox::parseItems(listed.body, targets)) {
                if (cancel_.load())
                    return;
                bool dropped = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    dropped = cancelledFiles_.count(item.id) > 0;
                }
                if (!dropped) {
                    tasks.push_back(pcoutbox::task(item, order));
                    continue;
                }
                if (pcoutbox::report(link, item.id, false, "cancelled on the console") == pcsaves::Outcome::Done) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    cancelledFiles_.erase(item.id);
                }
            }
            break;  // the same PC by its other address says the same
        }
        // A PC that is off or has no outbox is asked again later, not every minute.
        const int64_t again = pcoutbox::askAgainAt(probe, now());
        std::lock_guard<std::mutex> lock(mutex_);
        if (again > 0)
            outboxSkip_[host.preferred_address()] = again;
        else
            outboxSkip_.erase(host.preferred_address());
    }
    if (cancel_.load())
        return;
    if (!tasks.empty()) {
        brls::Logger::info("PC outbox: {} file(s) to bring", tasks.size());
        DownloadService::instance().submitAll(std::move(tasks));
    }
}

void PcSavesService::loop() {
    while (true) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return quit_ || (!queue_.empty() && !held_); });
            if (quit_)
                return;
            job = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
        }
        if (job.kind == Job::Kind::Backup) {
            runBackup(job);
        } else if (job.kind == Job::Kind::Outbox) {
            runOutbox(job);
        } else {
            pcsaves::Caps caps;
            pcsaves::Outcome why = pcsaves::Outcome::Unreachable;
            auto link = findHost(job.hosts, job.preferred, &cancel_, caps, &why);
            job.run(link.get(), why, &cancel_);
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
        }
        brls::sync([this] { stoppedIfIdle(); });
    }
}

void PcSavesService::runBackup(Job& job) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = true;
        status_.done = status_.total = 0;
    }
    touch();
    const auto started = std::chrono::steady_clock::now();
    pcsaves::Result total;
    pcsaves::Caps caps;
    auto link = findHost(job.hosts, job.preferred, &cancel_, caps, &total.outcome);
    if (link) {
        total.outcome = pcsaves::Outcome::Done;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_.host = link->address();
        }
        std::vector<std::string> consoles = job.consoles;
        if (job.all) {
            consoles.clear();
            for (const emu::Console& console : emu::consoles())
                consoles.push_back(console.slug);
        }
        for (const std::string& slug : consoles) {
            const pcsaves::Result r =
                pcsaves::backup(*link, emu::kDataRoot, slug, job.kinds, caps, &cancel_, [this](int done, int all) {
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        status_.done = done;
                        status_.total = all;
                    }
                    touch();
                });
            total.uploaded += r.uploaded;
            total.same += r.same;
            total.skipped += r.skipped;
            total.failed += r.failed;
            total.bytes += r.bytes;
            if (r.outcome == pcsaves::Outcome::Failed) {
                total.outcome = pcsaves::Outcome::Failed;
            } else if (r.outcome != pcsaves::Outcome::Done) {
                total.outcome = r.outcome;
                break;
            }
        }
    }

    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    brls::Logger::info("PC saves: backup to {}: outcome {}, {} sent, {} same, {} skipped, {} failed, {} bytes in "
                       "{:.1f} s ({:.2f} MB/s)",
                       link ? link->address() : std::string("-"), (int)total.outcome, total.uploaded, total.same,
                       total.skipped, total.failed, total.bytes, seconds,
                       seconds > 0 ? total.bytes / seconds / 1e6 : 0.0);

    const pcsaves::Pending ran{job.all, job.consoles};
    if (total.outcome == pcsaves::Outcome::Cancelled) {
        // Stopped for a stream or a game: it runs again afterwards, and the
        // file keeps it when the app closes first.
        pcsaves::addPending(pcsaves::pendingPath(emu::kDataRoot), ran);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!quit_)
            queue_.push_front(std::move(job));
    } else if (total.outcome == pcsaves::Outcome::Done || total.outcome == pcsaves::Outcome::Failed) {
        pcsaves::clearPending(pcsaves::pendingPath(emu::kDataRoot), ran);
    }
    if (ran.all && (total.outcome == pcsaves::Outcome::Done || total.outcome == pcsaves::Outcome::Failed)) {
        const int64_t when = now();
        brls::sync([when] {
            Settings::instance().set_pc_backup_last(when);
            Settings::instance().save();
        });
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = false;
        if (total.outcome != pcsaves::Outcome::Cancelled) {
            status_.hasLast = true;
            status_.last = total;
        }
    }
    touch();
}

void PcSavesService::suspend(std::function<void()> stopped) {
    suspended_++;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        held_ = true;
    }
    cancel_ = true;
    if (stopped)
        stopped_.push_back(std::move(stopped));
    updateOutboxTimer();  // no outbox polls during a stream
    touch();
    stoppedIfIdle();
}

void PcSavesService::resumeAll() {
    if (suspended_ > 0)
        suspended_--;
    if (suspended_ == 0) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            held_ = false;
        }
        cancel_ = false;
        wake_.notify_all();
    }
    updateOutboxTimer();
    touch();
}

void PcSavesService::stoppedIfIdle() {
    if (suspended_ == 0 || stopped_.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_)
            return;
    }
    auto ready = std::move(stopped_);
    stopped_.clear();
    for (auto& stopped : ready)
        stopped();
}

PcSavesService::Status PcSavesService::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Status s = status_;
    s.paused = suspended_ > 0;
    return s;
}
