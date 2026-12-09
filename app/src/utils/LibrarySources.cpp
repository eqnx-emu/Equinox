//
//  LibrarySources.cpp
//  Equinox
//

#include "LibrarySources.hpp"

#include "../torrent/core/magnet.h"
#include "../torrent/core/tracker.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>

namespace library {

std::vector<std::string> trackersOf(const std::string& magnet) {
    std::vector<std::string> out;
    if (magnet.size() > MAGNET_MAX_URI) return out;
    auto parsed = std::make_unique<magnet_t>();
    if (!magnet_parse(magnet.c_str(), parsed.get())) return out;
    for (uint32_t i = 0; i < parsed->num_trackers; i++) {
        const std::string tracker = parsed->trackers[i];
        if (std::find(out.begin(), out.end(), tracker) == out.end()) out.push_back(tracker);
    }
    return out;
}

bool fresh(const Sources& kept, std::time_t now) {
    return kept.at > 0 && now - kept.at < kSourcesFresh;
}

std::map<std::string, std::vector<std::string>> byTracker(const std::vector<Asked>& page, const SourcesById& kept,
                                                          std::time_t now) {
    std::map<std::string, std::vector<std::string>> out;
    for (const Asked& game : page) {
        const auto found = kept.find(game.id);
        if (found != kept.end() && fresh(found->second, now)) continue;
        for (const std::string& tracker : game.trackers) {
            std::vector<std::string>& ids = out[tracker];
            if (std::find(ids.begin(), ids.end(), game.id) == ids.end()) ids.push_back(game.id);
        }
    }
    return out;
}

std::vector<Request> inOrder(std::map<std::string, std::vector<std::string>> requests) {
    std::vector<Request> out;
    out.reserve(requests.size());
    for (auto& [tracker, ids] : requests) out.emplace_back(tracker, std::move(ids));
    const auto udp = [](const std::string& tracker) { return tracker.rfind("udp://", 0) == 0; };
    std::stable_sort(out.begin(), out.end(), [&](const Request& a, const Request& b) {
        if (a.second.size() != b.second.size()) return a.second.size() > b.second.size();
        return udp(a.first) && !udp(b.first);
    });
    return out;
}

std::string hostOf(const std::string& tracker) {
    const size_t scheme = tracker.find("://");
    size_t from = scheme == std::string::npos ? 0 : scheme + 3;
    // A user and password before the host never go to the log.
    const size_t pathAt = tracker.find_first_of("/?#", from);
    const size_t at = tracker.rfind('@', pathAt == std::string::npos ? std::string::npos : pathAt);
    if (at != std::string::npos && at >= from) from = at + 1;
    // [2001:db8::1]:6969: the address between the brackets.
    if (from < tracker.size() && tracker[from] == '[') {
        const size_t close = tracker.find(']', from);
        return close == std::string::npos ? "" : tracker.substr(from + 1, close - from - 1);
    }
    const size_t to = tracker.find_first_of(":/?#", from);
    return tracker.substr(from, to == std::string::npos ? std::string::npos : to - from);
}

namespace {

bool hashOf(const std::string& hex, uint8_t out[20]) {
    if (hex.size() != 40) return false;
    for (size_t i = 0; i < 20; i++) {
        unsigned byte = 0;
        for (size_t k = 0; k < 2; k++) {
            const char c = hex[i * 2 + k];
            const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (v < 0) return false;
            byte = byte * 16 + static_cast<unsigned>(v);
        }
        out[i] = static_cast<uint8_t>(byte);
    }
    return true;
}

bool scrapeNet(const std::string& tracker, const std::vector<std::string>& ids, std::vector<Sources>& out,
               const std::function<bool()>& stop) {
    std::vector<uint8_t> hashes(ids.size() * 20);
    for (size_t i = 0; i < ids.size(); i++)
        if (!hashOf(ids[i], &hashes[i * 20])) return false;
    std::vector<tracker_scrape_t> got(ids.size());
    const auto cancel = [](void* user) { return (*static_cast<const std::function<bool()>*>(user))() ? 1 : 0; };
    if (!tracker_scrape(tracker.c_str(), reinterpret_cast<const uint8_t(*)[20]>(hashes.data()), ids.size(),
                        got.data(), kScrapeTimeoutMs, cancel, const_cast<std::function<bool()>*>(&stop)))
        return false;
    out.assign(ids.size(), Sources{});
    for (size_t i = 0; i < ids.size(); i++)
        if (got[i].found) out[i] = {got[i].seeders, got[i].leechers, got[i].downloads, 0};
    return true;
}

}  // namespace

SourceFinder::SourceFinder(Store store, Scrape scrape, std::chrono::milliseconds gap)
    : store_(std::move(store)), scrape_(scrape ? std::move(scrape) : Scrape(scrapeNet)), gap_(gap) {
    worker_ = std::thread([this] { run(); });
}

SourceFinder::~SourceFinder() { shutdown(); }

void SourceFinder::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) worker_.join();
}

namespace {
std::atomic<SourceFinder*> appFinder{nullptr};
}

// Never destroyed: its values outlive every view. Its thread is ended by
// shutdownInstance() before main() returns: one still alive keeps the
// Homebrew Loader from loading what comes next.
SourceFinder& SourceFinder::instance() {
    static SourceFinder* finder = [] {
        auto* made = new SourceFinder();
        appFinder.store(made);
        return made;
    }();
    return *finder;
}

void SourceFinder::shutdownInstance() {
    if (SourceFinder* finder = appFinder.load()) finder->shutdown();
}

void SourceFinder::setLog(Log log) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_ = std::move(log);
}

void SourceFinder::note(const std::string& line) {
    Log log;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        log = log_;
    }
    if (!log) return;
    try {
        log(line);
    } catch (...) {
    }
}

void SourceFinder::want(const std::string& file, std::vector<Entry> page) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file_ = file;
        page_ = std::move(page);
        ticket_++;
    }
    wake_.notify_all();
}

void SourceFinder::heard(const std::string& id, const Sources& sources) noexcept {
    if ((sources.seeders < 0 && sources.peers < 0) || id.size() != 40) return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        Sources& kept = kept_[id];
        if (sources.seeders >= 0) {
            const int peers = sources.peers >= 0 ? sources.peers : kept.peers;
            kept = sources;
            kept.peers = peers;
            kept.at = std::time(nullptr);
        } else {
            // Only the peers: `at` stays when the counts were asked (0 if never),
            // so the counts are still asked, and no sooner than kSourcesFresh after a scrape.
            kept.peers = sources.peers;
        }
    } catch (...) {
        return;
    }
    version_++;
}

Sources SourceFinder::get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = kept_.find(id);
    return found == kept_.end() ? Sources{} : found->second;
}

bool SourceFinder::asking(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    // Nothing is asked for an entry without a magnet.
    if (id.empty() || stop_ || suspended_)
        return false;
    if (const auto found = kept_.find(id); found != kept_.end() && found->second.at > 0)
        return false;
    if (!loaded_)
        return true;
    if (done_ == ticket_)
        return false;
    // The catalog said its sources: nobody asks for them.
    return std::any_of(page_.begin(), page_.end(),
                       [&id](const Entry& entry) { return entry.id == id && entry.seeders < 0; });
}

SourcesById SourceFinder::all() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return kept_;
}

void SourceFinder::suspend() {
    std::lock_guard<std::mutex> lock(mutex_);
    suspended_++;
}

void SourceFinder::resume() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (suspended_ > 0) suspended_--;
    }
    wake_.notify_all();
}

bool SourceFinder::idle() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_ && done_ == ticket_;
}

void SourceFinder::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        if (!loaded_) {
            // The values kept, once, before the first page.
            lock.unlock();
            SourcesById kept = store_.sources();
            lock.lock();
            for (auto& [id, one] : kept) kept_.emplace(id, one);
            loaded_ = true;
            version_++;
        }
        wake_.wait(lock, [this] { return stop_ || (!suspended_ && done_ != ticket_); });
        if (stop_) break;
        const unsigned ticket = ticket_;
        const std::string file = file_;
        const std::vector<Entry> page = page_;
        const SourcesById kept = kept_;
        lock.unlock();

        // The links of the games that need asking, from the file.
        const std::time_t now = std::time(nullptr);
        std::vector<Asked> asked;
        for (const Entry& entry : page) {
            // Only details: no magnet, so no trackers to ask.
            if (entry.id.empty()) continue;
            // The catalog says them already.
            if (entry.seeders >= 0) continue;
            const auto found = kept.find(entry.id);
            if (found != kept.end() && fresh(found->second, now)) continue;
            Details details;
            if (readDetails(file, entry, details)) asked.push_back({entry.id, trackersOf(details.magnet)});
        }
        const std::vector<Request> requests = inOrder(byTracker(asked, kept, now));
        if (!requests.empty())
            note("Sources: " + std::to_string(asked.size()) + " of " + std::to_string(page.size()) +
                 " games to ask, " + std::to_string(requests.size()) + " trackers");
        const auto roundStart = Clock::now();
        const std::time_t roundAt = std::time(nullptr);

        lock.lock();
        SourcesById round;  // the most any tracker said of each game, this time
        // heard() wrote counts for it during this round: newer than what the round copied.
        const auto heardMeanwhile = [&](const std::string& id) {
            const auto found = kept_.find(id);
            return found != kept_.end() && found->second.seeders >= 0 && found->second.at >= roundAt;
        };
        std::set<std::string> heard;  // games one of whose trackers answered
        bool whole = true;
        size_t answered = 0, resting = 0;
        std::vector<std::string> silent;  // did not answer: rest, if another one did
        for (const auto& [tracker, ids] : requests) {
            // Did not answer a while ago: the others first, it is asked again later.
            if (const auto rest = restUntil_.find(tracker); rest != restUntil_.end()) {
                if (Clock::now() < rest->second) {
                    resting++;
                    continue;
                }
                restUntil_.erase(rest);
            }
            for (size_t first = 0; first < ids.size() && whole; first += TRACKER_SCRAPE_MAX) {
                const std::vector<std::string> chunk(
                    ids.begin() + first, ids.begin() + std::min(ids.size(), first + TRACKER_SCRAPE_MAX));
                // Not twice in kTrackerGap to one tracker.
                if (const auto last = lastAsked_.find(tracker); last != lastAsked_.end())
                    wake_.wait_until(lock, last->second + gap_, [&] { return !current(ticket); });
                if (!current(ticket)) {
                    whole = false;
                    break;
                }
                lastAsked_[tracker] = Clock::now();
                requests_++;
                lock.unlock();
                std::vector<Sources> said;
                const std::function<bool()> stop = [this, ticket] {
                    std::lock_guard<std::mutex> guard(mutex_);
                    return !current(ticket);
                };
                const auto asked0 = Clock::now();
                const bool replied = scrape_(tracker, chunk, said, stop) && said.size() == chunk.size();
                const long long ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - asked0).count();
                lock.lock();
                const bool cut = !current(ticket);
                // No answer (no network, a refusal): nothing learned, the old values stay.
                if (!replied) {
                    // Cut short by another page or leaving: not the tracker's fault.
                    if (!cut) {
                        silent.push_back(tracker);
                    } else {
                        whole = false;
                    }
                    lock.unlock();
                    note("Sources: " + hostOf(tracker) + (cut ? " cut short" : " no answer") + " after " +
                         std::to_string(ms) + " ms, " + std::to_string(chunk.size()) + " games");
                    lock.lock();
                    break;  // its other games wait with it
                }
                answered++;
                size_t known = 0;
                for (const Sources& one : said) known += one.seeders >= 0 ? 1 : 0;
                lock.unlock();
                note("Sources: " + hostOf(tracker) + " answered in " + std::to_string(ms) + " ms, knew " +
                     std::to_string(known) + " of " + std::to_string(chunk.size()));
                lock.lock();
                const std::time_t at = std::time(nullptr);
                for (size_t i = 0; i < chunk.size(); i++) {
                    heard.insert(chunk[i]);
                    if (said[i].seeders < 0) continue;
                    // Counts that came another way meanwhile: the larger stays.
                    const Sources before = heardMeanwhile(chunk[i]) ? kept_[chunk[i]] : Sources{};
                    Sources& most = round[chunk[i]];
                    most.seeders = std::max(most.seeders, before.seeders);
                    most.leechers = std::max(most.leechers, before.leechers);
                    most.downloads = std::max(most.downloads, before.downloads);
                    most.seeders = std::max(most.seeders, said[i].seeders);
                    most.leechers = std::max(most.leechers, said[i].leechers);
                    most.downloads = std::max(most.downloads, said[i].downloads);
                    most.at = at;
                    most.peers = kept_[chunk[i]].peers;  // what an announce gave stays
                    kept_[chunk[i]] = most;
                }
                version_++;
            }
            if (!whole) break;
        }
        // A tracker of theirs answered and none knew them: "—" for kSourcesFresh too.
        if (whole) {
            const std::time_t at = std::time(nullptr);
            for (const Asked& game : asked)
                if (heard.count(game.id) && !round.count(game.id) && !heardMeanwhile(game.id))
                    kept_[game.id] = {-1, -1, -1, at, kept_[game.id].peers};
        }
        // One answered: the network works, the silent ones are down. None
        // did: no network, and every tracker is asked again on the next page.
        if (answered > 0)
            for (const std::string& tracker : silent) restUntil_[tracker] = Clock::now() + kTrackerRest;
        if (!requests.empty()) {
            size_t valued = 0;
            for (const Asked& game : asked) valued += round.count(game.id);
            const long long ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - roundStart).count();
            lock.unlock();
            note("Sources: round " + std::string(whole ? "over" : "let go") + " in " + std::to_string(ms) + " ms: " +
                 std::to_string(valued) + " of " + std::to_string(asked.size()) + " games with a value; trackers " +
                 std::to_string(answered) + " answered, " + std::to_string(silent.size()) + " silent, " +
                 std::to_string(resting) + " resting");
            lock.lock();
            const SourcesById save = kept_;
            lock.unlock();
            store_.setSources(save);
            lock.lock();
            version_++;
        }
        // Let go for a suspend: asked again on resume. For another page: that one is next.
        if (whole || ticket != ticket_) {
            done_ = ticket;
            version_++;  // the round is over: "loading" becomes a value or "—"
        }
    }
}

}  // namespace library
