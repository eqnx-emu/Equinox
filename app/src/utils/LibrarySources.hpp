//
//  LibrarySources.hpp
//  Equinox
//
//  How many sources each game of the library page on the screen has: its
//  trackers are asked (a scrape: seeders, leechers, downloads), one request
//  per tracker for the whole page, off the UI thread. What they say is kept
//  on the card and shown at once; a game is asked again only once its value
//  is kSourcesFresh old. Never for a page the user did not open, never while
//  transfers are suspended (a stream, a game).
//

#pragma once

#include "LibraryCatalog.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace library {

constexpr std::time_t kSourcesFresh = 30 * 60;  // seconds: not asked again before
constexpr int kScrapeTimeoutMs = 5000;           // of one tracker
// Between two requests to the same tracker, whatever the page.
constexpr std::chrono::milliseconds kTrackerGap{10000};
// Its counts were asked of the trackers lately: not asked again. Peers alone
// (from an announce) leave `at` as it was: they never make a game fresh.
bool fresh(const Sources& kept, std::time_t now);

// A tracker that did not answer while another one did is not asked again for
// this long: the next pages are not kept waiting behind it. When none answered
// (no network), none rests.
constexpr std::chrono::minutes kTrackerRest{10};

// The trackers of a magnet link that can be asked: http, https and udp.
std::vector<std::string> trackersOf(const std::string& magnet);

// The requests a page needs: by tracker, the games to ask it, in the order
// given. A game whose value is younger than kSourcesFresh is not asked; one
// without a tracker never is. Each game goes to every tracker of its link.
struct Asked {
    std::string id;
    std::vector<std::string> trackers;
};
std::map<std::string, std::vector<std::string>> byTracker(const std::vector<Asked>& page, const SourcesById& kept,
                                                          std::time_t now);
// The order they are asked in: the trackers that know the most games of the
// page first, so values come early; at equal counts udp (one round trip)
// before http, then by name.
using Request = std::pair<std::string, std::vector<std::string>>;
std::vector<Request> inOrder(std::map<std::string, std::vector<std::string>> requests);
// "tracker.example.org" of "udp://tracker.example.org:1337/announce": for the
// log, never the whole address.
std::string hostOf(const std::string& tracker);

class SourceFinder {
  public:
    // What one tracker said of `ids`, one per id (seeders -1: it did not
    // know it). False when it did not answer, or has no scrape. `stop` says
    // the answer is no longer wanted.
    using Scrape = std::function<bool(const std::string& tracker, const std::vector<std::string>& ids,
                                      std::vector<Sources>& out, const std::function<bool()>& stop)>;

    // scrape: the network by default (tracker_scrape).
    explicit SourceFinder(Store store = Store(), Scrape scrape = nullptr,
                          std::chrono::milliseconds gap = kTrackerGap);
    ~SourceFinder();
    SourceFinder(const SourceFinder&) = delete;
    SourceFinder& operator=(const SourceFinder&) = delete;

    // The app's: its values and its pauses between requests last as long as it.
    static SourceFinder& instance();
    // Leaving the app: the app's finder, if it was ever made, stops (see shutdown).
    static void shutdownInstance();

    // Its thread ends, and is waited for: a request on the way is cancelled
    // (its socket polls the stop every 100 ms) and a pause between requests is
    // cut short. Only a name lookup cannot be cut: it ends at its own timeout.
    // Once is enough; the destructor does it too. Afterwards nothing is asked.
    void shutdown();

    // The games of the page on the screen, from the catalog in `file`: their
    // links are read there, off the UI thread. The page before is not asked
    // any more. An empty one asks nothing.
    void want(const std::string& file, std::vector<Entry> page);
    // What another request learned of a game (the torrent's announce): its
    // counts when the tracker says them (complete/incomplete), kept as if a
    // scrape had said them; else only the peers it gave, which leave counts
    // already known as they are. Saved with the next round. One with neither
    // (< 0) is ignored. Any thread; never throws.
    void heard(const std::string& id, const Sources& sources) noexcept;
    // As kept, whatever its age; at == 0 when there is nothing.
    Sources get(const std::string& id) const;
    SourcesById all() const;
    // Still being asked: on the page wanted, with no value yet, and its round
    // not over (nor let go for a suspend). "Loading" rather than "—".
    bool asking(const std::string& id) const;
    // Moves each time a value came: what is drawn of them is old.
    unsigned version() const { return version_.load(); }

    // A line for library.log per round and per tracker: hosts only, no
    // address. Called on the finder's thread; it must not throw.
    using Log = std::function<void(const std::string&)>;
    void setLog(Log log);

    // Nested, as transfers::suspend: what is being asked is let go.
    void suspend();
    void resume();

    // Requests sent so far, for the tests.
    size_t requests() const { return requests_.load(); }
    // Every page wanted so far was asked or let go, and saved: for the tests.
    bool idle() const;

  private:
    using Clock = std::chrono::steady_clock;

    Store store_;
    Scrape scrape_;
    std::chrono::milliseconds gap_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool loaded_ = false, stop_ = false;
    int suspended_ = 0;
    std::string file_;
    std::vector<Entry> page_;
    unsigned ticket_ = 0, done_ = 0;  // of the page wanted, of the last one asked
    SourcesById kept_;
    std::map<std::string, Clock::time_point> lastAsked_;  // by tracker
    std::map<std::string, Clock::time_point> restUntil_;  // by tracker that did not answer
    Log log_;
    std::atomic<unsigned> version_{0};
    std::atomic<size_t> requests_{0};
    std::thread worker_;

    void run();
    void note(const std::string& line);  // without the lock
    // False when the page moved on, or the finder stops or is suspended.
    bool current(unsigned ticket) const { return !stop_ && !suspended_ && ticket == ticket_; }
};

}  // namespace library
