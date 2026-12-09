#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"
#include "torrent_swarm.hpp"

#include "torrent/core/peer.h"
#include "torrent/core/storage.h"
#include "torrent/core/sha1.h"
#include "torrent/core/torrent.h"
#include "torrent/core/tracker.h"
#include "torrent/core/util.h"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <chrono>
#include <algorithm>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace fx = torrent_fixtures;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t kPiece = 32 * 1024;
constexpr size_t kMiB = 1024 * 1024;

// The most memory the process held so far, in MiB.
double peakMemory() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    return counters.PeakWorkingSetSize / 1048576.0;
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss / 1024.0;
#endif
}
constexpr size_t kSize = 3 * kPiece + 5000;

// Plays the UI thread until `done` holds.
bool pump(const std::function<bool()>& done, int seconds = 20) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    for (;;) {
        brls::runSync();
        if (done()) return true;
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::string writeTorrent(const fs::path& dir, const std::string& text,
                         const std::string& name = "test.torrent") {
    const fs::path file = dir / name;
    fx::writeFile(file, text.data(), text.size());
    return file.generic_string();
}

// The service running with its queue saved under <dir>/state.
struct Started {
    TorrentService& service = TorrentService::instance();
    explicit Started(const fs::path& dir) {
        torrent_debug_loopback_peers(1);  // the Swarm of these tests
        // No seed after Done and no fixed port, but where a test asks.
        service.setLiveSeeding(false);
        service.setListenPort(0);
        service.start((dir / "state").generic_string());
        // TORRENT_TEST_LOG=1 shows what the engine says.
        if (getenv("TORRENT_TEST_LOG"))
            log_set_sink([](const char* line) { fprintf(stderr, "%s\n", line); });
    }
    ~Started() {
        service.shutdown();
        brls::runSync();
    }
};

TorrentStatus status(const std::string& name) {
    for (const TorrentStatus& s : TorrentService::instance().snapshot())
        if (s.name == name) return s;
    return {};
}

TorrentState state(const std::string& name) { return status(name).state; }

// Pieces 0 and 3 of `data` where the engine keeps <name> while it downloads.
void writeHalf(const fs::path& dir, const std::string& name, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> disk(kSize, 0);
    std::copy(data.begin(), data.begin() + kPiece, disk.begin());
    std::copy(data.begin() + 3 * kPiece, data.end(), disk.begin() + 3 * kPiece);
    fx::writeFile(dir / (name + ".part") / name, disk.data(), disk.size());
}

}  // namespace

TEST_CASE("speed history: one sample a second, the last two minutes, oldest first") {
    TorrentSpeedHistory history;
    const Clock::time_point t0 = Clock::now();
    const auto at = [t0](int ms) { return t0 + std::chrono::milliseconds(ms); };
    const size_t n = TorrentSpeedHistory::kSeconds;

    history.advance(at(0), 999);  // the first call only starts the clock
    for (uint32_t v : history.samples()) CHECK(v == 0);

    history.advance(at(900), 10);  // not a whole second yet
    CHECK(history.samples()[n - 1] == 0);
    history.advance(at(1000), 10);
    history.advance(at(1100), 11);  // the same second: no new sample
    history.advance(at(2000), 20);
    TorrentSpeedHistory::Samples s = history.samples();
    CHECK(s[n - 2] == 10);
    CHECK(s[n - 1] == 20);
    CHECK(s[n - 3] == 0);

    // A gap is filled with the value given for it: 0 while paused.
    history.advance(at(5000), 0);
    history.advance(at(6000), 60);
    s = history.samples();
    CHECK(s[n - 1] == 60);
    CHECK(s[n - 2] == 0);
    CHECK(s[n - 4] == 0);
    CHECK(s[n - 5] == 20);
    CHECK(s[n - 6] == 10);

    // The window: what is older than two minutes is gone.
    for (int i = 0; i < 119; i++) history.advance(at(7000 + i * 1000), 100 + i);
    s = history.samples();
    CHECK(s[0] == 60);
    CHECK(s[1] == 100);
    CHECK(s[n - 1] == 218);
    history.advance(at(126000), 300);
    s = history.samples();
    CHECK(s[0] == 100);
    CHECK(s[n - 1] == 300);

    // Longer away than the window: all of it is the gap's value.
    history.advance(at(126000 + 500 * 1000), 0);
    for (uint32_t v : history.samples()) CHECK(v == 0);
}

TEST_CASE("suspend: counted, and `stopped` comes once nothing runs") {
    TorrentService& service = TorrentService::instance();
    const fs::path dir = fx::freshDir("equinox-torrent-count");

    // Not started: nothing to stop.
    bool early = false;
    service.suspend([&early] { early = true; });
    CHECK(early);
    CHECK(service.suspended());
    service.resumeAll();
    CHECK_FALSE(service.suspended());

    Started started(dir);
    bool first = false;
    service.suspend([&first] { first = true; });
    CHECK(service.suspended());
    CHECK(pump([&first] { return first; }));

    // Already stopped: at once, without the worker.
    bool second = false;
    service.suspend([&second] { second = true; });
    CHECK(second);

    service.resumeAll();
    CHECK(service.suspended());
    service.resumeAll();
    CHECK_FALSE(service.suspended());
    service.resumeAll();  // one too many is ignored
    CHECK_FALSE(service.suspended());
}

TEST_CASE("pieces: as many in flight as the memory set aside for them holds") {
    const auto inflight = [](int64_t length) { return TorrentService::inflightPieces(length); };
    CHECK(inflight(16 * 1024) == 2);
    CHECK(inflight(1 * kMiB) == 2);
    CHECK(inflight(4 * kMiB) == 2);
    CHECK(inflight(8 * kMiB) == 2);
    CHECK(inflight(16 * kMiB) == 2);
    CHECK(inflight(16 * kMiB + 1) == 0);
    CHECK(inflight(32 * kMiB) == 0);
    CHECK(inflight(0) == 0);
    CHECK(inflight(-1) == 0);
    // Every buffer the engine holds of one piece, at every length it takes.
    for (int64_t length = 16 * 1024; length <= TorrentService::kMaxPieceLength; length *= 2) {
        REQUIRE(inflight(length) >= 1);
        CHECK((inflight(length) + TorrentService::kSparePieceBuffers) * length <= TorrentService::kPieceMemory);
    }
}

TEST_CASE("submit: only a torrent the engine and the card can take") {
    const fs::path dir = fx::freshDir("equinox-torrent-submit");
    Started started(dir);
    TorrentService& service = started.service;
    const std::string dest = (dir / "out").generic_string();
    const std::vector<uint8_t> data = fx::payload(kSize);
    const auto submit = [&](const std::string& text, const std::vector<uint32_t>& files = {}) {
        return service.submitTorrentFile(writeTorrent(dir, text), dest, files);
    };

    CHECK(service.submitTorrentFile((dir / "missing.torrent").generic_string(), dest) ==
          TorrentRefusal::NotTorrent);
    CHECK(submit("not a torrent") == TorrentRefusal::NotTorrent);
    CHECK(submit(fx::torrent(data, "a.iso", kPiece, "")) == TorrentRefusal::NoTracker);
    const size_t large = static_cast<size_t>(TorrentService::kMaxPieceLength) * 2;
    CHECK(submit(fx::torrent(data, "a.iso", large)) == TorrentRefusal::PiecesTooLarge);
    CHECK(submit(fx::torrent(data, "a.iso", TorrentService::kMaxPieceLength + 16384)) ==
          TorrentRefusal::PiecesTooLarge);
    // The refusal comes with the length, to be said with it.
    TorrentInfo big;
    CHECK(TorrentService::inspect(writeTorrent(dir, fx::torrent(data, "a.iso", large)), big) ==
          TorrentRefusal::PiecesTooLarge);
    CHECK(big.pieceLength == large);
    for (const size_t mib : {4, 8, 16}) {
        CHECK(TorrentService::inspect(writeTorrent(dir, fx::torrent(data, "a.iso", mib * kMiB)), big) ==
              TorrentRefusal::None);
        CHECK(big.pieceLength == mib * kMiB);
    }

    const std::string multi = fx::multiTorrent(
        data, "set", {{"a.bin", kPiece}, {"sub/b.bin", kPiece}, {"c.bin", kPiece + 5000}}, kPiece);
    CHECK(submit(multi, {3}) == TorrentRefusal::NoFiles);  // not in it
    TorrentInfo info;
    REQUIRE(TorrentService::inspect(writeTorrent(dir, multi), info) == TorrentRefusal::None);
    CHECK(info.id.size() == 40);
    CHECK(info.name == "set");
    CHECK(info.size == kSize);
    REQUIRE(info.files.size() == 3);
    CHECK(info.files[1].path == "sub/b.bin");
    CHECK(info.files[2].size == kPiece + 5000);
    CHECK(TorrentService::inspect(writeTorrent(dir, "junk"), info) == TorrentRefusal::NotTorrent);

    fx::writeFile(dir / "out" / "a.iso", "x", 1);
    CHECK(submit(fx::torrent(data, "a.iso", kPiece)) == TorrentRefusal::Exists);
    CHECK(service.snapshot().empty());
    CHECK_FALSE(fs::exists(dir / "state" / "queue.json"));
}

TEST_CASE("a whole partial file is verified, renamed and reported Done") {
    const fs::path dir = fx::freshDir("equinox-torrent-done");
    Started started(dir);
    TorrentService& service = started.service;
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::writeFile(dir / "game.iso.part" / "game.iso", data.data(), data.size());
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));

    std::vector<TorrentEvent> events;
    const int token = service.subscribe([&events](const TorrentEvent& e) { events.push_back(e); });

    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    CHECK(service.submitTorrentFile(torrent, dir.generic_string()) != TorrentRefusal::None);
    const TorrentStatus queued = status("game.iso");
    CHECK(queued.id.size() == 40);
    CHECK(queued.bytesTotal == kSize);
    CHECK(queued.piecesTotal == 4);
    CHECK(queued.filesTotal == 1);
    CHECK(queued.dest == (dir / "game.iso").generic_string());

    REQUIRE(pump([] { return state("game.iso") == TorrentState::Done; }));
    brls::runSync();
    const TorrentStatus done = status("game.iso");
    CHECK(done.piecesDone == 4);
    CHECK(done.bytesDone == kSize);
    CHECK(done.error.empty());
    CHECK(fx::readFile(dir / "game.iso") == data);
    CHECK_FALSE(fs::exists(dir / "game.iso.part"));
    REQUIRE_FALSE(events.empty());
    CHECK(events.front().status.state == TorrentState::Queued);
    CHECK(events.back().status.state == TorrentState::Done);
    CHECK(events.size() < 20);  // aggregated, not one per block

    // Only a finished one is cleared, and its file stays.
    service.clear("unknown");
    service.clear(done.id);
    REQUIRE(pump([&events] { return events.back().removed; }));
    CHECK(service.snapshot().empty());
    CHECK(fs::exists(dir / "game.iso"));
    CHECK_FALSE(fs::exists(dir / "state" / (done.id + ".torrent")));

    service.unsubscribe(token);
}

TEST_CASE("suspend and pause stop the engine; the checkpoint resumes it") {
    const fs::path dir = fx::freshDir("equinox-torrent-suspend");
    const std::vector<uint8_t> data = fx::payload(kSize);
    writeHalf(dir, "game.iso", data);
    const fs::path part = dir / "game.iso.part";
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));
    TorrentService& service = TorrentService::instance();
    auto downloading = [] {
        const TorrentStatus s = status("game.iso");
        return s.state == TorrentState::Running && s.piecesDone == 2;
    };

    Started started(dir);
    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    const std::string id = status("game.iso").id;
    REQUIRE(pump(downloading));
    CHECK(status("game.iso").bytesDone == kPiece + 5000);

    bool stopped = false;
    service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&stopped] { return stopped; }));
    CHECK(state("game.iso") == TorrentState::Queued);
    CHECK(fs::exists(part / "bitfield"));
    // While suspended nothing starts.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(state("game.iso") == TorrentState::Queued);

    // The saved bitfield is trusted on the way back: a rescan would lose the
    // piece damaged here. (The pass before completion catches it.)
    std::vector<uint8_t> disk = fx::readFile(part / "game.iso");
    disk[10] ^= 0xFF;
    fx::writeFile(part / "game.iso", disk.data(), disk.size());
    service.resumeAll();
    REQUIRE(pump(downloading));

    service.pause(id);
    CHECK(state("game.iso") == TorrentState::Paused);
    CHECK(status("game.iso").pause == TorrentPause::User);
    service.pause("someone else");
    service.resume("someone else");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    brls::runSync();
    CHECK(state("game.iso") == TorrentState::Paused);
    service.resume(id);
    REQUIRE(pump(downloading));

    std::vector<TorrentEvent> events;
    const int token = service.subscribe([&events](const TorrentEvent& e) { events.push_back(e); });
    service.cancel(id);
    REQUIRE(pump([&events] { return !events.empty() && events.back().removed; }));
    service.unsubscribe(token);
    CHECK(service.snapshot().empty());
    CHECK_FALSE(fs::exists(part));
    CHECK_FALSE(fs::exists(dir / "state" / (id + ".torrent")));
}

TEST_CASE("queue: one downloads, the others wait in the order they came") {
    const fs::path dir = fx::freshDir("equinox-torrent-queue");
    Started started(dir);
    TorrentService& service = started.service;
    const std::string dest = dir.generic_string();
    // Different content, so different info hashes; none can finish (no peers).
    for (const char* name : {"a.iso", "b.iso", "c.iso"}) {
        std::vector<uint8_t> data = fx::payload(kSize);
        data[0] = static_cast<uint8_t>(name[0]);
        REQUIRE(service.submitTorrentFile(
                    writeTorrent(dir, fx::torrent(data, name, kPiece), std::string(name) + ".torrent"),
                    dest) == TorrentRefusal::None);
    }
    const auto states = [&service] {
        std::string out;
        for (const TorrentStatus& s : service.snapshot())
            out += s.name.substr(0, 1) + "QVRPFD"[static_cast<int>(s.state)];
        return out;
    };

    // Another torrent that would download to the same name is not taken.
    std::vector<uint8_t> other = fx::payload(kSize);
    other[1] ^= 0x55;
    CHECK(service.submitTorrentFile(
              writeTorrent(dir, fx::torrent(other, "b.iso", kPiece), "other.torrent"), dest) ==
          TorrentRefusal::NameTaken);

    REQUIRE(pump([&states] { return states() == "aRbQcQ"; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(states() == "aRbQcQ");  // and it stays so

    // The one downloading pauses: the next in line takes over.
    service.pause(status("a.iso").id);
    REQUIRE(pump([&states] { return states() == "aPbRcQ"; }));
    // Resumed, it does not push the running one out: it waits its turn.
    service.resume(status("a.iso").id);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(states() == "aQbRcQ");
    // It is first in the queue, so it is next when the running one leaves.
    service.cancel(status("b.iso").id);
    REQUIRE(pump([&states] { return states() == "aRcQ"; }));

    service.pauseAll();
    REQUIRE(pump([&states] { return states() == "aPcP"; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(states() == "aPcP");
    service.resumePaused();
    REQUIRE(pump([&states] { return states() == "aRcQ"; }));

    // Every event names its torrent.
    std::vector<TorrentEvent> events;
    const int token = service.subscribe([&events](const TorrentEvent& e) { events.push_back(e); });
    service.pause(status("c.iso").id);
    REQUIRE(pump([&events] { return !events.empty(); }));
    CHECK(events.back().status.id == status("c.iso").id);
    CHECK(events.back().status.state == TorrentState::Paused);
    service.unsubscribe(token);
}

TEST_CASE("the queue is saved: it comes back, and paused stays paused") {
    const fs::path dir = fx::freshDir("equinox-torrent-saved");
    const fs::path queueFile = dir / "state" / "queue.json";
    TorrentService& service = TorrentService::instance();
    const std::string dest = dir.generic_string();
    const std::vector<uint8_t> first = fx::payload(kSize);
    std::vector<uint8_t> second = first, third = first;
    second[0] ^= 1;
    third[0] ^= 2;
    writeHalf(dir, "a.iso", first);
    const std::string multi = fx::multiTorrent(
        third, "set", {{"a.bin", kPiece}, {"b.bin", kPiece}, {"c.bin", kPiece + 5000}}, kPiece);
    std::string idA, idB;
    const auto downloading = [] {
        const TorrentStatus s = status("a.iso");
        return s.state == TorrentState::Running && s.piecesDone == 2;
    };

    {
        Started started(dir);
        const std::string a = writeTorrent(dir, fx::torrent(first, "a.iso", kPiece), "a.torrent");
        REQUIRE(service.submitTorrentFile(a, dest) == TorrentRefusal::None);
        REQUIRE(service.submitTorrentFile(
                    writeTorrent(dir, fx::torrent(second, "b.iso", kPiece), "b.torrent"), dest) ==
                TorrentRefusal::None);
        REQUIRE(service.submitTorrentFile(writeTorrent(dir, multi, "c.torrent"), dest, {2, 0}) ==
                TorrentRefusal::None);
        idA = status("a.iso").id;
        idB = status("b.iso").id;
        service.pause(idB);
        REQUIRE(pump(downloading));
        // The queue keeps its own copy: the user's .torrent may go.
        fs::remove(a);
        CHECK(fs::exists(dir / "state" / (idA + ".torrent")));
        // Written while it downloads, not only on the way out.
        REQUIRE(pump([&queueFile] { return fs::exists(queueFile); }));
    }
    CHECK(service.snapshot().empty());
    CHECK_FALSE(fs::exists(dir / "state" / "queue.json.tmp"));

    {
        Started started(dir);
        const std::vector<TorrentStatus> all = service.snapshot();
        REQUIRE(all.size() == 3);
        CHECK(all[0].name == "a.iso");
        CHECK(all[1].name == "b.iso");
        CHECK(all[2].name == "set");
        CHECK(all[1].state == TorrentState::Paused);
        CHECK(all[1].pause == TorrentPause::User);
        CHECK(all[2].filesChosen == 2);
        CHECK(all[2].filesTotal == 3);
        CHECK(all[2].bytesTotal == 2 * kPiece + 5000);
        CHECK(all[0].bytesDone == kPiece + 5000);  // shown before its turn comes
        // What was downloading goes on by itself, from its checkpoint.
        REQUIRE(pump(downloading));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(state("b.iso") == TorrentState::Paused);
        CHECK(state("set") == TorrentState::Queued);
    }

    // A save cut between its two renames leaves queue.json.old: it is used
    // when queue.json is missing or damaged.
    fs::copy_file(queueFile, dir / "state" / "queue.json.old");
    fx::writeFile(queueFile, "{\"torrents\": [", 14);
    {
        Started started(dir);
        CHECK(service.snapshot().size() == 3);
        CHECK(state("b.iso") == TorrentState::Paused);
    }

    // An entry whose .torrent copy is gone or damaged is dropped, the rest stay.
    fs::remove(dir / "state" / (idA + ".torrent"));
    fx::writeFile(dir / "state" / (idB + ".torrent"), "junk", 4);
    {
        Started started(dir);
        const std::vector<TorrentStatus> all = service.snapshot();
        REQUIRE(all.size() == 1);
        CHECK(all[0].name == "set");
    }

    // Nothing readable at all: an empty queue, and the service still works.
    fx::writeFile(queueFile, "\x01\x02 not json", 11);
    fx::writeFile(dir / "state" / "queue.json.old", "[1, 2", 5);
    {
        Started started(dir);
        CHECK(service.snapshot().empty());
        REQUIRE(service.submitTorrentFile(
                    writeTorrent(dir, fx::torrent(second, "b.iso", kPiece), "b.torrent"), dest) ==
                TorrentRefusal::None);
        REQUIRE(pump([] { return state("b.iso") == TorrentState::Running; }));
    }
    {
        Started started(dir);
        CHECK(service.snapshot().size() == 1);
    }
}

TEST_CASE("several files: only the chosen ones are downloaded and reach the card") {
    const fs::path dir = fx::freshDir("equinox-torrent-files");
    const std::vector<uint8_t> data = fx::payload(4 * kPiece + 5000);
    // b.bin ends inside piece 2, which c.bin shares.
    const std::vector<fx::File> files = {
        {"a.bin", kPiece}, {"sub/b.bin", kPiece + 1000}, {"sub/c.bin", 2 * kPiece + 4000}};
    fx::Swarm swarm(data, kPiece);
    const std::string torrent = writeTorrent(
        dir, fx::multiTorrent(data, "set", files, kPiece, swarm.announceUrl()));
    Started started(dir);
    TorrentService& service = started.service;

    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string(), {0, 2}) ==
            TorrentRefusal::None);
    const TorrentStatus queued = status("set");
    CHECK(queued.filesChosen == 2);
    CHECK(queued.bytesTotal == 3 * kPiece + 4000);
    CHECK(queued.piecesTotal == 4);  // piece 1 holds only b.bin

    REQUIRE(pump([] { return state("set") == TorrentState::Done; }));
    const TorrentStatus done = status("set");
    CHECK(done.bytesDone == done.bytesTotal);
    CHECK(done.piecesDone == 4);
    CHECK(done.dest == (dir / "set").generic_string());
    const std::vector<uint8_t> a(data.begin(), data.begin() + kPiece);
    const std::vector<uint8_t> c(data.begin() + 2 * kPiece + 1000, data.end());
    CHECK(fx::readFile(dir / "set" / "a.bin") == a);
    CHECK(fx::readFile(dir / "set" / "sub" / "c.bin") == c);
    CHECK_FALSE(fs::exists(dir / "set" / "sub" / "b.bin"));
    CHECK_FALSE(fs::exists(dir / "set.part"));
    // The piece of the file left out was never asked for.
    CHECK(swarm.bytesSent() == 4 * kPiece + 5000 - kPiece);

    // The tracker hears that it finished.
    CHECK(pump([&swarm] { return swarm.announced("event=completed"); }, 5));
}

TEST_CASE("a restart in the middle goes on from the checkpoint") {
    const fs::path dir = fx::freshDir("equinox-torrent-restart");
    const size_t size = 24 * kPiece + 777;
    const std::vector<uint8_t> data = fx::payload(size);
    fx::Swarm swarm(data, kPiece);
    swarm.setBlockDelay(20);
    const std::string torrent =
        writeTorrent(dir, fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()));
    TorrentService& service = TorrentService::instance();
    uint32_t before = 0;
    {
        Started started(dir);
        REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(pump([] { return status("game.iso").piecesDone >= 4; }));
        before = status("game.iso").piecesDone;
        CHECK(before < 24);
    }
    swarm.setBlockDelay(0);
    // The seed drops the requests that the closed engine left behind.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t sent = swarm.bytesSent();
    {
        Started started(dir);
        CHECK(status("game.iso").bytesDone > 0);
        REQUIRE(pump([] { return state("game.iso") == TorrentState::Done; }));
    }
    CHECK(fx::readFile(dir / "game.iso") == data);
    // What it had was not downloaded again (a piece in flight may be).
    CHECK(swarm.bytesSent() - sent <= size - (before - 2) * kPiece);
}

TEST_CASE("a full card pauses the torrent with the reason; resume tries again") {
    const fs::path dir = fx::freshDir("equinox-torrent-full");
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::Swarm swarm(data, kPiece);
    const std::string torrent =
        writeTorrent(dir, fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()));
    TorrentService& service = TorrentService::instance();

    storage_debug_no_space(1);
    {
        Started started(dir);
        REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(pump([] { return state("game.iso") == TorrentState::Paused; }));
        const TorrentStatus full = status("game.iso");
        CHECK(full.pause == TorrentPause::DiskFull);
        CHECK(full.error.find("space") != std::string::npos);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(state("game.iso") == TorrentState::Paused);  // it does not retry by itself
    }
    {
        // The reason survives a restart.
        Started started(dir);
        const TorrentStatus full = status("game.iso");
        CHECK(full.state == TorrentState::Paused);
        CHECK(full.pause == TorrentPause::DiskFull);
        CHECK(full.error.find("space") != std::string::npos);

        storage_debug_no_space(0);
        service.resume(full.id);
        REQUIRE(pump([] { return state("game.iso") == TorrentState::Done; }));
        CHECK(status("game.iso").error.empty());
    }
    storage_debug_no_space(0);
    CHECK(fx::readFile(dir / "game.iso") == data);
}

TEST_CASE("a download that cannot start fails with the reason; resume tries again") {
    const fs::path dir = fx::freshDir("equinox-torrent-blocked");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));
    // A file where the download's folder goes.
    fx::writeFile(dir / "game.iso.part", "x", 1);
    Started started(dir);
    TorrentService& service = started.service;

    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    REQUIRE(pump([] { return state("game.iso") == TorrentState::Failed; }));
    const TorrentStatus failed = status("game.iso");
    CHECK(failed.error.find("game.iso.part") != std::string::npos);
    CHECK(failed.pause == TorrentPause::None);

    fs::remove(dir / "game.iso.part");
    service.resume(failed.id);
    REQUIRE(pump([] { return state("game.iso") == TorrentState::Running; }));
    CHECK(status("game.iso").error.empty());
}

TEST_CASE("suspend does not wait for an announce stuck in the resolver") {
    const fs::path dir = fx::freshDir("equinox-torrent-stall");
    const std::vector<uint8_t> data = fx::payload(kSize);
    writeHalf(dir, "game.iso", data);
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));
    TorrentService& service = TorrentService::instance();

    tracker_debug_stall_ms(6000);
    service.start((dir / "state").generic_string());
    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    REQUIRE(pump([] { return state("game.iso") == TorrentState::Running; }));

    const Clock::time_point asked = Clock::now();
    bool stopped = false;
    service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&stopped] { return stopped; }));
    const double waited = std::chrono::duration<double>(Clock::now() - asked).count();
    MESSAGE("stopped after " << waited << " s");
    CHECK(waited >= 1.5);  // it gave the announce its two seconds
    CHECK(waited < 3.5);   // and no more, with four still to go
    CHECK(fs::exists(dir / "game.iso.part" / "bitfield"));

    // The announce is still out there: shutdown waits for it, so no thread
    // outlives the app.
    service.shutdown();
    const double total = std::chrono::duration<double>(Clock::now() - asked).count();
    MESSAGE("shutdown returned after " << total << " s");
    CHECK(total >= 4.0);
    service.resumeAll();
    brls::runSync();
    tracker_debug_stall_ms(0);
}

// MARK: - Magnet links

namespace {

std::string magnetOf(const std::string& info, const std::string& more) {
    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    char hex[41];
    for (int i = 0; i < 20; i++) snprintf(hex + i * 2, 3, "%02x", hash[i]);
    return std::string("magnet:?xt=urn:btih:") + hex + more;
}

TorrentStatus statusOf(const std::string& id) {
    for (const TorrentStatus& s : TorrentService::instance().snapshot())
        if (s.id == id) return s;
    return {};
}

}  // namespace

TEST_CASE("magnet: only a link the engine can follow is taken") {
    const fs::path dir = fx::freshDir("equinox-magnet-refusals");
    Started started(dir);
    TorrentService& service = started.service;
    const std::string hash = "0123456789abcdef0123456789abcdef01234567";
    CHECK(service.submitMagnet("http://example.com/x.torrent", dir.generic_string()) ==
          TorrentRefusal::BadMagnet);
    CHECK(service.submitMagnet("magnet:?xt=urn:btih:1234", dir.generic_string()) ==
          TorrentRefusal::BadMagnet);
    // No DHT here: a link has to say whom to ask.
    CHECK(service.submitMagnet("magnet:?xt=urn:btih:" + hash + "&dn=x", dir.generic_string()) ==
          TorrentRefusal::NoPeerSource);
    CHECK(service.submitMagnet("magnet:?xt=urn:btih:" + hash + "&x.pe=pc.lan:6881",
                               dir.generic_string()) == TorrentRefusal::NoPeerSource);
    CHECK(service.snapshot().empty());
    CHECK(TorrentService::magnetId("magnet:?xt=urn:btih:" + hash) == hash);
    CHECK(TorrentService::magnetId("magnet:?dn=x").empty());

    service.suspend(nullptr);  // nothing is asked: the entry stays as it is
    REQUIRE(service.submitMagnet("magnet:?xt=urn:btih:" + hash + "&dn=named&x.pe=10.1.2.3:6881",
                                 dir.generic_string()) == TorrentRefusal::None);
    CHECK(statusOf(hash).name == "named");
    CHECK(statusOf(hash).state == TorrentState::FetchingInfo);
    CHECK(service.submitMagnet("magnet:?xt=urn:btih:" + hash + "&x.pe=10.1.2.3:6881",
                               dir.generic_string()) == TorrentRefusal::Queued);
    service.resumeAll();
}

TEST_CASE("magnet: the file list comes from a peer and the download goes on as any other") {
    const fs::path dir = fx::freshDir("equinox-magnet-single");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "linked.bin", kPiece);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    Started started(dir);
    TorrentService& service = started.service;

    const std::string link = magnetOf(info, "&dn=shown%20first&tr=" + swarm.announceUrl());
    const std::string id = TorrentService::magnetId(link);
    REQUIRE(service.submitMagnet(link, dir.generic_string(), "From the library") == TorrentRefusal::None);
    CHECK(statusOf(id).name == "From the library");

    // Where it installs is said with the link, before its file list comes.
    service.setInstall(id, TorrentInstall::Internal);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Done; }));
    CHECK(statusOf(id).name == "linked.bin");
    CHECK(statusOf(id).install == TorrentInstall::Internal);
    CHECK(fx::readFile(dir / "linked.bin") == data);
    // The queue keeps the torrent the link was turned into.
    CHECK(fs::exists(dir / "state" / (id + ".torrent")));
    CHECK(service.submitMagnet(link, dir.generic_string()) == TorrentRefusal::Exists);
}

TEST_CASE("magnet: asked by the download sheet, one file waits too; cancelling leaves nothing in the queue") {
    const fs::path dir = fx::freshDir("equinox-magnet-ask");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "asked.bin", kPiece);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Mute, info);  // offers the list, never sends it
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    {
        Started started(dir);
        TorrentService& service = started.service;
        // Cancelled while the list is asked for: out of the queue, nothing on the card.
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Asked", true) == TorrentRefusal::None);
        REQUIRE(pump([&] { return swarm.metadataRequests() > 0; }));
        service.cancel(id);
        REQUIRE(pump([&] { return service.snapshot().empty(); }));
        CHECK_FALSE(fs::exists(dir / "asked.bin.part"));
        CHECK_FALSE(fs::exists(dir / "state" / (id + ".torrent")));

        // Cancelled and asked again at once, the first maybe still on its way out: the second is the one cancelled next.
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Asked", true) == TorrentRefusal::None);
        service.cancel(id);
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Asked", true) == TorrentRefusal::None);
        CHECK(service.snapshot().size() == 1);
        service.cancel(id);
        REQUIRE(pump([&] { return service.snapshot().empty(); }));

        // Asked again, and closed before the list came: it still waits for the user after a restart.
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Asked", true) == TorrentRefusal::None);
        brls::runSync();
    }
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    {
        Started started(dir);
        TorrentService& service = started.service;
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
        TorrentInfo pending;
        REQUIRE(service.pendingFiles(id, pending));
        REQUIRE(pending.files.size() == 1);
        CHECK(pending.files[0].size == kSize);
        // Nothing is downloaded before the sheet says so.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(statusOf(id).state == TorrentState::Choosing);
        CHECK(swarm.bytesSent() == 0);
        // Cancelled with the list on the screen: gone too, with the copy of the torrent.
        service.cancel(id);
        REQUIRE(pump([&] { return service.snapshot().empty(); }));
        CHECK_FALSE(fs::exists(dir / "asked.bin"));

        // Confirmed: the place is said first, then the files; both are kept and it downloads.
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Asked", true) == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
        service.setInstall(id, TorrentInstall::Internal);
        REQUIRE(service.chooseFiles(id, {}) == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Done; }));
        CHECK(statusOf(id).install == TorrentInstall::Internal);
        CHECK(fx::readFile(dir / "asked.bin") == data);
    }
    Started started(dir);
    CHECK(statusOf(id).state == TorrentState::Done);
    CHECK(statusOf(id).install == TorrentInstall::Internal);
}

TEST_CASE("magnet: the torrent is kept once it came; the sheet opens again from it without any peer") {
    const fs::path dir = fx::freshDir("equinox-magnet-kept");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "kept.bin", kPiece);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    const fs::path kept = dir / "state" / "meta" / (id + ".torrent");
    Started started(dir);
    TorrentService& service = started.service;
    REQUIRE(service.submitMagnet(link, dir.generic_string(), "Kept", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
    // The sheet cancelled: out of the queue, but what came is kept.
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));
    CHECK(fs::exists(kept));
    const int asked = swarm.metadataRequests();
    // Again, with a link whose only peer answers nobody: at once, from the card.
    const std::string dead = magnetOf(info, "&x.pe=127.0.0.1:9");
    const auto at = std::chrono::steady_clock::now();
    REQUIRE(service.submitMagnet(dead, dir.generic_string(), "Kept", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
    MESSAGE("the kept torrent opened in " << took << " s");
    CHECK(took < 1.0);
    CHECK(swarm.metadataRequests() == asked);
    TorrentInfo pending;
    REQUIRE(service.pendingFiles(id, pending));
    REQUIRE(pending.files.size() == 1);
    CHECK(pending.files[0].size == kSize);
    // Queued from it: the download needs the seed, not the list.
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));
    REQUIRE(service.submitMagnet(link, dir.generic_string(), "Kept") == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Done; }));
    CHECK(swarm.metadataRequests() == asked);
    CHECK(fx::readFile(dir / "kept.bin") == data);
}

TEST_CASE("magnet: cancelled while it asks, nothing is kept; a kept torrent of another hash goes") {
    const fs::path dir = fx::freshDir("equinox-magnet-kept-bad");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "bad.bin", kPiece);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Mute, info);  // offers the list, never sends it
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    const fs::path kept = dir / "state" / "meta" / (id + ".torrent");
    Started started(dir);
    TorrentService& service = started.service;
    REQUIRE(service.submitMagnet(link, dir.generic_string(), "Bad", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return swarm.metadataRequests() > 0; }));
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));
    CHECK_FALSE(fs::exists(kept));

    // Under its name, the torrent of something else, then a damaged one: not
    // used, asked for again and replaced.
    const std::string other = "d4:info" + fx::infoDict(fx::payload(kSize + 1), "other.bin", kPiece) + "e";
    for (const std::string& wrong : {other, other.substr(0, other.size() / 2)}) {
        fs::create_directories(kept.parent_path());
        fx::writeFile(kept, wrong.data(), wrong.size());
        swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
        const int asked = swarm.metadataRequests();
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Bad", true) == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
        CHECK(statusOf(id).name == "bad.bin");
        CHECK(swarm.metadataRequests() > asked);
        const std::vector<uint8_t> now = fx::readFile(kept);
        CHECK(std::string(now.begin(), now.end()) != wrong);
        service.cancel(id);
        REQUIRE(pump([&] { return service.snapshot().empty(); }));
    }
}

TEST_CASE("magnet: several files wait for a choice; a direct peer is enough, without a tracker") {
    const fs::path dir = fx::freshDir("equinox-magnet-files");
    const std::vector<uint8_t> data = fx::payload(4 * kPiece + 5000);
    const std::vector<fx::File> files = {
        {"a.bin", kPiece}, {"sub/b.bin", kPiece + 1000}, {"sub/c.bin", 2 * kPiece + 4000}};
    const std::string whole = fx::multiTorrent(data, "pack", files, kPiece);
    // The info dictionary of that torrent: what follows "4:info", less the last "e".
    const size_t at = whole.find("4:info") + 6;
    const std::string info = whole.substr(at, whole.size() - at - 1);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    {
        Started started(dir);
        TorrentService& service = started.service;
        REQUIRE(service.submitMagnet(link, dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }));
        CHECK(statusOf(id).name == "pack");
        CHECK(statusOf(id).filesTotal == 3);
        TorrentInfo pending;
        REQUIRE(service.pendingFiles(id, pending));
        REQUIRE(pending.files.size() == 3);
        CHECK(pending.files[1].path == "sub/b.bin");
        CHECK(pending.files[1].size == kPiece + 1000);
        // It waits: nothing is downloaded without the choice.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(statusOf(id).state == TorrentState::Choosing);
        CHECK(swarm.bytesSent() == 0);
        CHECK(service.chooseFiles(id, {7}) == TorrentRefusal::NoFiles);
    }
    // The choice survives a restart: the list is not asked again.
    const int asked = swarm.metadataRequests();
    Started started(dir);
    TorrentService& service = started.service;
    CHECK(statusOf(id).state == TorrentState::Choosing);
    REQUIRE(service.chooseFiles(id, {0, 2}) == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Done; }));
    CHECK(swarm.metadataRequests() == asked);
    CHECK(swarm.announces().empty());  // no tracker in the link: the peer was dialed
    const std::vector<uint8_t> a(data.begin(), data.begin() + kPiece);
    CHECK(fx::readFile(dir / "pack" / "a.bin") == a);
    CHECK_FALSE(fs::exists(dir / "pack" / "sub" / "b.bin"));
    TorrentInfo none;
    CHECK(!service.pendingFiles(id, none));
}

TEST_CASE("magnet: nobody sends the list: failed with the reason, and resume asks again") {
    const fs::path dir = fx::freshDir("equinox-magnet-timeout");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "late.bin", kPiece);
    fx::Swarm swarm(data, kPiece);  // a peer without the extension protocol
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    {
        Started started(dir);
        TorrentService& service = started.service;
        service.debugMetadataTimeout(1200);
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Late") == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Failed; }));
        CHECK(statusOf(id).why == TorrentRefusal::NoMetadata);
        CHECK(statusOf(id).name == "Late");
        CHECK(statusOf(id).install == TorrentInstall::Unset);
        service.setInstall(id, TorrentInstall::SdCard);
        brls::runSync();
    }
    // Failed stays failed, with its reason, after a restart.
    Started started(dir);
    TorrentService& service = started.service;
    CHECK(statusOf(id).install == TorrentInstall::SdCard);
    CHECK(statusOf(id).state == TorrentState::Failed);
    CHECK(statusOf(id).why == TorrentRefusal::NoMetadata);
    CHECK(statusOf(id).name == "Late");
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    service.resume(id);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Done; }));
    CHECK(statusOf(id).why == TorrentRefusal::None);
    CHECK(fx::readFile(dir / "late.bin") == data);
    service.debugMetadataTimeout(0);
}

TEST_CASE("magnet: the fetch obeys pause, cancel, suspend and a restart") {
    const fs::path dir = fx::freshDir("equinox-magnet-control");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::string info = fx::infoDict(data, "held.bin", kPiece);
    fx::Swarm swarm(data, kPiece);
    swarm.setMetadata(fx::Swarm::Metadata::Mute, info);  // offers the list, never sends it
    const std::string link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
    const std::string id = TorrentService::magnetId(link);
    {
        Started started(dir);
        TorrentService& service = started.service;
        REQUIRE(service.submitMagnet(link, dir.generic_string(), "Held") == TorrentRefusal::None);
        REQUIRE(pump([&] { return swarm.metadataRequests() > 0; }));

        // Suspend: stopped within the two seconds everything else gets.
        bool stopped = false;
        const auto before = Clock::now();
        service.suspend([&stopped] { stopped = true; });
        REQUIRE(pump([&stopped] { return stopped; }, 5));
        CHECK(Clock::now() - before < std::chrono::milliseconds(2500));
        CHECK(statusOf(id).state == TorrentState::FetchingInfo);
        const int asked = swarm.metadataRequests();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(swarm.metadataRequests() == asked);
        service.resumeAll();
        REQUIRE(pump([&] { return swarm.metadataRequests() > asked; }));

        service.pause(id);
        CHECK(statusOf(id).state == TorrentState::Paused);
    }
    {
        // Paused stays paused; resumed, it asks again and gets it.
        Started started(dir);
        TorrentService& service = started.service;
        CHECK(statusOf(id).state == TorrentState::Paused);
        CHECK(statusOf(id).name == "Held");
        const int asked = swarm.metadataRequests();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(swarm.metadataRequests() == asked);
        service.resume(id);
        CHECK(statusOf(id).state == TorrentState::FetchingInfo);
        REQUIRE(pump([&] { return swarm.metadataRequests() > asked; }));
    }
    // Closed while asking: it asks again at the next start. Cancelled, it is gone.
    Started started(dir);
    TorrentService& service = started.service;
    CHECK(statusOf(id).state == TorrentState::FetchingInfo);
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));
    CHECK_FALSE(fs::exists(dir / "state" / (id + ".torrent")));
    const std::vector<uint8_t> saved = fx::readFile(dir / "state" / "queue.json");
    CHECK(pump([&] {
        const std::vector<uint8_t> now = fx::readFile(dir / "state" / "queue.json");
        return std::string(now.begin(), now.end()).find(id) == std::string::npos;
    }, 5));
}

// MARK: - Prefetch

namespace {

// What the prefetch says, as library.log gets it.
struct Notes {
    std::mutex mutex;
    std::vector<std::string> lines;
    Notes() {
        TorrentService::instance().setNotes([this](const std::string& line) {
            std::lock_guard<std::mutex> lock(mutex);
            lines.push_back(line);
        });
    }
    ~Notes() { TorrentService::instance().setNotes(nullptr); }
    bool has(const std::string& part) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const std::string& line : lines)
            if (line.find(part) != std::string::npos) return true;
        return false;
    }
};

std::vector<uint8_t> bytesOf(const std::string& text) { return {text.begin(), text.end()}; }

using Items = std::vector<TorrentService::PrefetchItem>;
using Fetch = TorrentService::PrefetchState;

// A game of the library as the prefetch gets it: its link, and the catalog's info_dict.
TorrentService::PrefetchItem itemOf(const std::string& link, const std::string& infoDict = {}, bool sheet = false) {
    TorrentService::PrefetchItem item;
    item.id = TorrentService::magnetId(link);
    item.sheet = sheet;
    item.details = [link, infoDict](std::string& magnet, std::vector<uint8_t>& info) {
        magnet = link;
        info = bytesOf(infoDict);
        return true;
    };
    return item;
}

TorrentService::PrefetchState stateOf(const TorrentService& service, const std::string& id) {
    const auto states = service.prefetchStates();
    const auto found = states.find(id);
    return found == states.end() ? TorrentService::PrefetchState::Unknown : found->second;
}

// A game with its own swarm.
struct Game {
    std::vector<uint8_t> data;
    std::string info;
    fx::Swarm swarm;
    std::string link, id;
    Game(size_t size, const std::string& name, fx::Swarm::Metadata mode)
        : data(fx::payload(size)), info(fx::infoDict(data, name, kPiece)), swarm(data, kPiece) {
        swarm.setMetadata(mode, info);
        link = magnetOf(info, "&x.pe=" + swarm.seedAddress());
        id = TorrentService::magnetId(link);
    }
};

// The prefetch's test hook on the time, put back however the test ends.
struct Timeout {
    TorrentService& service;
    Timeout(TorrentService& service, uint32_t ms, uint32_t pageMs = 0) : service(service) {
        service.debugMetadataTimeout(ms, pageMs);
    }
    ~Timeout() { service.debugMetadataTimeout(0); }
};

// Where the note about `id` saying `what` is among the notes, or -1.
int noteAt(Notes& notes, const std::string& id, const std::string& what) {
    std::lock_guard<std::mutex> lock(notes.mutex);
    for (size_t i = 0; i < notes.lines.size(); i++)
        if (notes.lines[i].find(id.substr(0, 8)) != std::string::npos && notes.lines[i].find(what) != std::string::npos)
            return static_cast<int>(i);
    return -1;
}

}  // namespace

TEST_CASE("prefetch: the file list is on the card before Download; the sheet opens from it at once") {
    const fs::path dir = fx::freshDir("equinox-prefetch");
    Game game(kSize, "early.bin", fx::Swarm::Metadata::Serve);
    const std::string& id = game.id;
    const fs::path kept = dir / "state" / "meta" / (id + ".torrent");
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    CHECK(stateOf(service, id) == Fetch::Unknown);
    const unsigned version = service.prefetchVersion();
    service.prefetch({itemOf(game.link)});
    CHECK(stateOf(service, id) == Fetch::Busy);
    REQUIRE(pump([&] { return stateOf(service, id) == Fetch::Ready; }));
    CHECK(fs::exists(kept));
    CHECK(service.prefetchVersion() > version);
    CHECK(service.snapshot().empty());  // nothing queued
    CHECK(notes.has("from peers in"));
    CHECK(notes.has("asking the peers"));

    // Download: from the card, with a link nobody answers on.
    const int asked = game.swarm.metadataRequests();
    const std::string dead = magnetOf(game.info, "&x.pe=127.0.0.1:9");
    REQUIRE(service.submitMagnet(dead, dir.generic_string(), "Early", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }, 2));
    CHECK(game.swarm.metadataRequests() == asked);
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));

    // Seen again after the library was left: on the card, no peer asked.
    service.stopPrefetch();
    CHECK(stateOf(service, id) == Fetch::Unknown);
    service.prefetch({itemOf(dead)});
    REQUIRE(pump([&] { return stateOf(service, id) == Fetch::Ready; }, 5));
    CHECK(notes.has("already on the card"));
    CHECK(game.swarm.metadataRequests() == asked);
}

TEST_CASE("prefetch: a file list already on the card is not asked for") {
    const fs::path dir = fx::freshDir("equinox-prefetch-card");
    Game game(kSize, "card.bin", fx::Swarm::Metadata::Serve);
    {
        Started started(dir);
        REQUIRE(started.service.submitMagnet(game.link, dir.generic_string(), "Card", true) == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(game.id).state == TorrentState::Choosing; }));
        started.service.cancel(game.id);
        REQUIRE(pump([&] { return started.service.snapshot().empty(); }));
    }
    const int asked = game.swarm.metadataRequests();
    Notes notes;
    Started started(dir);
    started.service.prefetch({itemOf(game.link)});
    REQUIRE(pump([&] { return stateOf(started.service, game.id) == Fetch::Ready; }, 5));
    CHECK(notes.has("already on the card"));
    CHECK(game.swarm.metadataRequests() == asked);
}

TEST_CASE("prefetch: the catalog's info_dict is kept without any peer; one of another torrent is not") {
    const fs::path dir = fx::freshDir("equinox-prefetch-info");
    Game game(kSize, "listed.bin", fx::Swarm::Metadata::Mute);
    const std::string& id = game.id;
    const fs::path kept = dir / "state" / "meta" / (id + ".torrent");
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;

    // Another torrent's: the peers are asked instead.
    service.prefetch({itemOf(game.link, fx::infoDict(fx::payload(kSize + 1), "other.bin", kPiece))});
    REQUIRE(pump([&] { return game.swarm.metadataRequests() > 0; }));
    CHECK_FALSE(fs::exists(kept));
    service.stopPrefetch();
    REQUIRE(pump([&] { return notes.has("cancelled"); }, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    const int asked = game.swarm.metadataRequests();
    service.prefetch({itemOf(game.link, game.info)});
    REQUIRE(pump([&] { return stateOf(service, id) == Fetch::Ready; }, 5));
    CHECK(fs::exists(kept));
    CHECK(notes.has("from the catalog's info_dict"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(game.swarm.metadataRequests() == asked);
    REQUIRE(service.submitMagnet(game.link, dir.generic_string(), "Listed", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }, 2));
    CHECK(statusOf(id).name == "listed.bin");
}

TEST_CASE("prefetch: the games of the page in their order, one at a time; the card and the catalog first") {
    const fs::path dir = fx::freshDir("equinox-prefetch-order");
    Game first(kSize, "first.bin", fx::Swarm::Metadata::Serve);
    Game second(kSize + 1, "second.bin", fx::Swarm::Metadata::Serve);
    Game listed(kSize + 2, "listed.bin", fx::Swarm::Metadata::Mute);
    Game third(kSize + 3, "third.bin", fx::Swarm::Metadata::Serve);
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    TorrentService::PrefetchItem broken = itemOf(third.link);
    broken.id = std::string(40, 'a');
    broken.details = [](std::string&, std::vector<uint8_t>&) { return false; };

    service.prefetch({itemOf(first.link), itemOf(second.link), itemOf(listed.link, listed.info), broken,
                      itemOf(third.link)});
    REQUIRE(pump([&] { return stateOf(service, third.id) == Fetch::Ready; }));
    CHECK(stateOf(service, first.id) == Fetch::Ready);
    CHECK(stateOf(service, second.id) == Fetch::Ready);
    CHECK(stateOf(service, listed.id) == Fetch::Ready);
    CHECK(stateOf(service, broken.id) == Fetch::Failed);
    CHECK(listed.swarm.metadataRequests() == 0);
    // In the order of the list, each one after the one before ended.
    const int a = noteAt(notes, first.id, "asking"), aDone = noteAt(notes, first.id, "from peers");
    const int b = noteAt(notes, second.id, "asking"), bDone = noteAt(notes, second.id, "from peers");
    const int c = noteAt(notes, third.id, "asking");
    CHECK(a >= 0);
    CHECK(a < aDone);
    CHECK(aDone < b);
    CHECK(b < bDone);
    CHECK(bDone < c);
    // The card and the catalog of every game before any peer.
    const int fromCatalog = noteAt(notes, listed.id, "from the catalog's info_dict");
    const int noLink = noteAt(notes, broken.id, "no magnet link");
    CHECK(fromCatalog >= 0);
    CHECK(fromCatalog < a);
    CHECK(noLink >= 0);
    CHECK(noLink < a);
}

TEST_CASE("prefetch: another page forgets the games that wait; the fetch running ends and is kept") {
    const fs::path dir = fx::freshDir("equinox-prefetch-page");
    Game slow(kSize, "slow.bin", fx::Swarm::Metadata::Mute);
    Game left(kSize + 1, "left.bin", fx::Swarm::Metadata::Serve);
    Game next(kSize + 2, "next.bin", fx::Swarm::Metadata::Serve);
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    Timeout timeout(service, 2000);

    service.prefetch({itemOf(slow.link), itemOf(left.link)});
    REQUIRE(pump([&] { return slow.swarm.metadataRequests() > 0; }));
    CHECK(stateOf(service, left.id) == Fetch::Busy);
    service.prefetch({itemOf(next.link)});
    CHECK(stateOf(service, left.id) == Fetch::Unknown);
    CHECK(stateOf(service, slow.id) == Fetch::Busy);  // still asking
    REQUIRE(pump([&] { return stateOf(service, next.id) == Fetch::Ready; }));
    CHECK(stateOf(service, slow.id) == Fetch::Failed);  // it ran out, not cancelled
    CHECK_FALSE(notes.has("cancelled"));
    CHECK(left.swarm.metadataRequests() == 0);

    // One that failed is asked again when it comes back, not while it stays.
    const int asked = slow.swarm.metadataRequests();
    service.prefetch({itemOf(next.link), itemOf(slow.link)});
    REQUIRE(pump([&] { return slow.swarm.metadataRequests() > asked; }));
    REQUIRE(pump([&] { return stateOf(service, slow.id) == Fetch::Failed; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int again = slow.swarm.metadataRequests();
    service.prefetch({itemOf(slow.link), itemOf(next.link)});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    brls::runSync();
    CHECK(stateOf(service, slow.id) == Fetch::Failed);
    CHECK(slow.swarm.metadataRequests() == again);

    // The sheet's game: again, with the whole time; the sheet closed, the same
    // fetch goes on in the time of the page, and fails.
    service.prefetch({itemOf(slow.link, {}, true), itemOf(next.link)});
    CHECK(stateOf(service, slow.id) == Fetch::Busy);
    REQUIRE(pump([&] { return noteAt(notes, slow.id, "asking the peers (the sheet's)") >= 0; }));
    service.prefetch({itemOf(slow.link), itemOf(next.link)});
    CHECK(noteAt(notes, slow.id, "back to the time of the page") >= 0);
    REQUIRE(pump([&] { return stateOf(service, slow.id) == Fetch::Failed; }));
    CHECK(noteAt(notes, slow.id, "cancelled") < 0);
    {
        // Asked in the time of the page twice: first, and back on the page; the sheet's once.
        std::lock_guard<std::mutex> lock(notes.mutex);
        CHECK(std::count_if(notes.lines.begin(), notes.lines.end(), [&](const std::string& line) {
                  return line.find(slow.id.substr(0, 8)) != std::string::npos &&
                         line.find("asking the peers") != std::string::npos;
              }) == 3);
    }
}

TEST_CASE("prefetch: the sheet opened on a game being asked takes its fetch over, with the whole time") {
    const fs::path dir = fx::freshDir("equinox-prefetch-promote");
    Game game(kSize, "promoted.bin", fx::Swarm::Metadata::Mute);
    Game other(kSize + 1, "demoted.bin", fx::Swarm::Metadata::Mute);
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    Timeout timeout(service, 5000, 2000);  // the page's 2 s, the sheet's 5 s
    const auto asks = [&](const std::string& id) {
        std::lock_guard<std::mutex> lock(notes.mutex);
        return std::count_if(notes.lines.begin(), notes.lines.end(), [&](const std::string& line) {
            return line.find(id.substr(0, 8)) != std::string::npos && line.find("asking the peers") != std::string::npos;
        });
    };

    // Asked for the page, then its sheet opens: the same fetch, past the page's time.
    const auto began = Clock::now();
    service.prefetch({itemOf(game.link)});
    REQUIRE(pump([&] { return game.swarm.metadataRequests() > 0; }));
    service.prefetch({itemOf(game.link, {}, true)});
    REQUIRE(notes.has("promoted to the sheet's"));
    REQUIRE_FALSE(notes.has("no file list after"));  // promoted in the page's time
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    brls::runSync();
    CHECK(stateOf(service, game.id) == Fetch::Busy);
    REQUIRE(pump([&] { return stateOf(service, game.id) == Fetch::Failed; }, 10));
    CHECK(Clock::now() - began >= std::chrono::milliseconds(4500));
    CHECK(asks(game.id) == 1);
    CHECK(noteAt(notes, game.id, "cancelled") < 0);

    // The sheet's, closed past the page's time: it ends then, not cancelled, not asked again.
    service.prefetch({itemOf(other.link, {}, true)});
    REQUIRE(pump([&] { return other.swarm.metadataRequests() > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    service.prefetch({itemOf(other.link)});
    CHECK(noteAt(notes, other.id, "back to the time of the page") >= 0);
    REQUIRE(pump([&] { return stateOf(service, other.id) == Fetch::Failed; }, 2));
    CHECK(asks(other.id) == 1);
    CHECK(noteAt(notes, other.id, "cancelled") < 0);
}

TEST_CASE("prefetch: the games of the page on the card are never the ones trimmed") {
    const fs::path dir = fx::freshDir("equinox-prefetch-keep");
    Game shown(kSize, "shown.bin", fx::Swarm::Metadata::Serve);
    Game more(kSize + 1, "more.bin", fx::Swarm::Metadata::Serve);
    const fs::path meta = dir / "state" / "meta";
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    service.prefetch({itemOf(shown.link)});
    REQUIRE(pump([&] { return stateOf(service, shown.id) == Fetch::Ready; }));
    // The oldest on the card, behind a full card of newer ones.
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24);
    fs::last_write_time(meta / (shown.id + ".torrent"), old);
    for (size_t i = 0; i < TorrentService::kKeptTorrents; i++) {
        std::string name = std::to_string(i);
        name.insert(0, 40 - name.size(), '0');
        fx::writeFile(meta / (name + ".torrent"), "x", 1);
    }
    const auto count = [&] {
        size_t kept = 0;
        for (const auto& entry : fs::directory_iterator(meta))
            kept += entry.path().extension() == ".torrent" ? 1 : 0;
        return kept;
    };
    service.prefetch({itemOf(shown.link), itemOf(more.link)});
    REQUIRE(pump([&] { return stateOf(service, more.id) == Fetch::Ready; }));
    // Trimmed once the page's lists are in: the page's one stays past the limit.
    REQUIRE(pump([&] { return count() == TorrentService::kKeptTorrents + 1; }, 5));
    CHECK(fs::exists(meta / (shown.id + ".torrent")));
    CHECK(fs::exists(meta / (more.id + ".torrent")));
}

TEST_CASE("prefetch: cancelled when the library is left, during a stream, and for a link of the queue") {
    const fs::path dir = fx::freshDir("equinox-prefetch-stop");
    Game game(kSize, "wait.bin", fx::Swarm::Metadata::Mute);  // offers the list, never sends it
    const std::string& id = game.id;
    fx::Swarm& swarm = game.swarm;
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;

    // The library left: the fetch stops, and nothing asks any more.
    service.prefetch({itemOf(game.link)});
    REQUIRE(pump([&] { return swarm.metadataRequests() > 0; }));
    service.stopPrefetch();
    CHECK(stateOf(service, id) == Fetch::Unknown);
    REQUIRE(pump([&] { return notes.has("cancelled"); }, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    int asked = swarm.metadataRequests();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(swarm.metadataRequests() == asked);

    // A stream: stopped within the two seconds everything else gets; asked again after.
    service.prefetch({itemOf(game.link)});
    REQUIRE(pump([&] { return swarm.metadataRequests() > asked; }));
    bool stopped = false;
    const auto before = Clock::now();
    service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&stopped] { return stopped; }, 5));
    CHECK(Clock::now() - before < std::chrono::milliseconds(2500));
    CHECK(stateOf(service, id) == Fetch::Busy);
    asked = swarm.metadataRequests();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(swarm.metadataRequests() == asked);
    service.resumeAll();
    REQUIRE(pump([&] { return swarm.metadataRequests() > asked; }));

    // Download of the same game: the prefetch's fetch goes on for it.
    const int cancels = [&] {
        std::lock_guard<std::mutex> lock(notes.mutex);
        return static_cast<int>(std::count_if(notes.lines.begin(), notes.lines.end(), [](const std::string& line) {
            return line.find("cancelled") != std::string::npos;
        }));
    }();
    REQUIRE(service.submitMagnet(game.link, dir.generic_string(), "Wait", true) == TorrentRefusal::None);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, game.info);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }, 30));
    {
        std::lock_guard<std::mutex> lock(notes.mutex);
        CHECK(std::count_if(notes.lines.begin(), notes.lines.end(), [](const std::string& line) {
                  return line.find("cancelled") != std::string::npos;
              }) == cancels);
    }
    CHECK(stateOf(service, id) == Fetch::Ready);
    service.cancel(id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));

    // Another link waiting in the queue goes first; the page waits, and goes on after.
    Game other(kSize + 7, "other.bin", fx::Swarm::Metadata::Mute);
    Game fresh(kSize + 3, "fresh.bin", fx::Swarm::Metadata::Mute);
    service.stopPrefetch();
    service.prefetch({itemOf(fresh.link)});
    REQUIRE(pump([&] { return fresh.swarm.metadataRequests() > 0; }));
    REQUIRE(service.submitMagnet(other.link, dir.generic_string(), "Other") == TorrentRefusal::None);
    REQUIRE(pump([&] { return other.swarm.metadataRequests() > 0; }));
    CHECK(noteAt(notes, fresh.id, "cancelled") >= 0);
    CHECK(stateOf(service, fresh.id) == Fetch::Busy);
    const int waited = fresh.swarm.metadataRequests();
    service.cancel(other.id);
    REQUIRE(pump([&] { return service.snapshot().empty(); }));
    REQUIRE(pump([&] { return fresh.swarm.metadataRequests() > waited; }));
}

TEST_CASE("prefetch: a tracker at /ann is announced to, and what it says of the swarm goes to the sources") {
    const fs::path dir = fx::freshDir("equinox-prefetch-ann");
    Game game(kSize, "ann.bin", fx::Swarm::Metadata::Serve);
    std::string tracker = game.swarm.announceUrl();
    tracker.replace(tracker.rfind("/announce"), 9, "/ann");
    const std::string link = magnetOf(game.info, "&tr=" + tracker);
    struct Said {
        std::mutex mutex;
        std::vector<std::string> lines;
        Said() {
            TorrentService::instance().setSwarms(
                [this](const std::string& id, int32_t seeders, int32_t leechers, int32_t peers) {
                    std::lock_guard<std::mutex> lock(mutex);
                    lines.push_back(id + " " + std::to_string(seeders) + " " + std::to_string(leechers) + " " +
                                    std::to_string(peers));
                });
        }
        ~Said() { TorrentService::instance().setSwarms(nullptr); }
    } said;
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    service.prefetch({itemOf(link)});
    REQUIRE(pump([&] { return stateOf(service, game.id) == Fetch::Ready; }));
    {
        std::lock_guard<std::mutex> lock(said.mutex);
        CHECK(std::count(said.lines.begin(), said.lines.end(), game.id + " 3 4 1") == 1);
    }
    CHECK(notes.has("the trackers say 3 seeding, 4 downloading"));
    const std::vector<std::string> lines = game.swarm.announces();
    CHECK(std::any_of(lines.begin(), lines.end(),
                      [](const std::string& line) { return line.find("GET /ann?info_hash=") == 0; }));
}

TEST_CASE("prefetch: a Download that took the fetch over gets its own time when the prefetch runs out") {
    const fs::path dir = fx::freshDir("equinox-prefetch-late");
    Game game(kSize, "taken.bin", fx::Swarm::Metadata::Mute);
    const std::string& id = game.id;
    Notes notes;
    Started started(dir);
    TorrentService& service = started.service;
    Timeout timeout(service, 2000);
    service.prefetch({itemOf(game.link)});
    REQUIRE(pump([&] { return game.swarm.metadataRequests() > 0; }));
    REQUIRE(service.submitMagnet(game.link, dir.generic_string(), "Taken", true) == TorrentRefusal::None);
    REQUIRE(pump([&] { return notes.has("taken over by the download"); }, 2));
    // The prefetch's question was dropped and is not asked again in its time.
    game.swarm.setMetadata(fx::Swarm::Metadata::Serve, game.info);
    REQUIRE(pump([&] { return notes.has("no file list after"); }, 5));
    CHECK(statusOf(id).state != TorrentState::Failed);
    REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Choosing; }, 10));
}

TEST_CASE("pieces of 8 and 16 MiB: downloaded whole") {
    for (const size_t piece : {8 * kMiB, 16 * kMiB}) {
        CAPTURE(piece);
        const fs::path dir = fx::freshDir("equinox-torrent-large-pieces");
        const size_t size = 3 * piece + 12345;
        const std::vector<uint8_t> data = fx::payload(size);
        fx::Swarm swarm(data, piece);
        const std::string torrent =
            writeTorrent(dir, fx::torrent(data, "large.iso", piece, swarm.announceUrl()));
        TorrentService& service = TorrentService::instance();
        const double before = peakMemory();
        const auto start = Clock::now();
        {
            Started started(dir);
            REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
            REQUIRE(pump([] { return state("large.iso") == TorrentState::Done; }, 180));
            CHECK(status("large.iso").piecesTotal == 4);
        }
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        // The peak over what the test itself held before: the engine's buffers.
        MESSAGE("pieces of " << piece / kMiB << " MiB: " << size / 1048576.0 << " MiB in " << seconds
                             << " s, peak memory +" << peakMemory() - before << " MiB");
        // Each piece was checked against its SHA-1 by the engine; the file is the payload.
        const std::vector<uint8_t> got = fx::readFile(dir / "large.iso");
        CHECK(got.size() == size);
        CHECK(got == data);
    }
}

TEST_CASE("pieces of 16 MiB on the card without a checkpoint are hashed, and the missing one is downloaded") {
    const size_t piece = 16 * kMiB;
    const fs::path dir = fx::freshDir("equinox-torrent-large-resume");
    const size_t size = 2 * piece + 4321;
    const std::vector<uint8_t> data = fx::payload(size);
    fx::Swarm swarm(data, piece);
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "kept.iso", piece, swarm.announceUrl()));
    // Piece 0 and the tail are there; piece 1 is zeros.
    std::vector<uint8_t> disk(size, 0);
    std::copy(data.begin(), data.begin() + piece, disk.begin());
    std::copy(data.begin() + 2 * piece, data.end(), disk.begin() + 2 * piece);
    fx::writeFile(dir / "kept.iso.part" / "kept.iso", disk.data(), disk.size());
    disk = {};
    Started started(dir);
    REQUIRE(started.service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    REQUIRE(pump([] { return state("kept.iso") == TorrentState::Done; }, 180));
    CHECK(fx::readFile(dir / "kept.iso") == data);
    // Only the missing piece came from the seed.
    CHECK(swarm.bytesSent() >= piece);
    CHECK(swarm.bytesSent() < piece + kMiB);
}

TEST_CASE("magnet: a file list with pieces too large fails with the reason and their length") {
    const fs::path dir = fx::freshDir("equinox-magnet-pieces");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const size_t piece = 32 * kMiB;
    const std::string info = fx::infoDict(data, "huge.bin", piece);
    fx::Swarm swarm(data, piece);
    swarm.setMetadata(fx::Swarm::Metadata::Serve, info);
    const std::string link = magnetOf(info, "&tr=" + swarm.announceUrl());
    const std::string id = TorrentService::magnetId(link);
    {
        Started started(dir);
        REQUIRE(started.service.submitMagnet(link, dir.generic_string(), "Huge") == TorrentRefusal::None);
        REQUIRE(pump([&] { return statusOf(id).state == TorrentState::Failed; }));
        CHECK(statusOf(id).why == TorrentRefusal::PiecesTooLarge);
        CHECK(statusOf(id).pieceLength == piece);
    }
    // Kept with the queue.
    Started started(dir);
    CHECK(statusOf(id).why == TorrentRefusal::PiecesTooLarge);
    CHECK(statusOf(id).pieceLength == piece);
    CHECK_FALSE(fs::exists(dir / "huge.bin"));
}

// Not a test: what writing to the disk costs, with pieces of 4 and 16 MiB, for
// the performance log's item on fwrite. Run with --no-skip -tc="bench*".
TEST_CASE("bench: writing pieces of 4 and 16 MiB" * doctest::skip()) {
    perf_on = 1;
    for (const size_t piece : {4 * kMiB, 16 * kMiB}) {
        const fs::path dir = fx::freshDir("equinox-torrent-bench");
        const std::vector<uint8_t> data = fx::payload(256 * kMiB);
        fx::Swarm swarm(data, piece);
        const std::string torrent = writeTorrent(dir, fx::torrent(data, "bench.bin", piece, swarm.announceUrl()));
        Started started(dir);
        for (int c = 0; c < PERF_COUNTERS; c++)
            perf_take(c);
        const auto at = std::chrono::steady_clock::now();
        REQUIRE(started.service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(pump([] { return state("bench.bin") == TorrentState::Done; }, 120));
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
        const perf_counter_t written = perf_take(PERF_STORAGE_WRITE), flushed = perf_take(PERF_STORAGE_FLUSH),
                             tick = perf_take(PERF_TORRENT_TICK), wait = perf_take(PERF_HASH_WAIT);
        const double mb = static_cast<double>(written.bytes) / kMiB;
        MESSAGE("piece " << piece / kMiB << " MiB: " << mb << " MB in " << seconds << " s | fwrite "
                         << written.total_us / 1000.0 << " ms (" << written.total_us / 1000.0 / mb
                         << " ms/MB, " << written.count << " calls, max " << written.max_us / 1000.0
                         << " ms) | fflush " << flushed.total_us / 1000.0 << " ms x" << flushed.count
                         << " | tick " << tick.total_us / 1000.0 << " ms | hash wait " << wait.total_us / 1000.0
                         << " ms");
    }
    perf_on = 0;
}

TEST_CASE("peers: 48 at most in applet mode when memory is short, 96 otherwise") {
    constexpr uint64_t floor = TorrentService::kPeerMemoryFloor;
    CHECK(TorrentService::peerCap(false, 0) == 96);
    CHECK(TorrentService::peerCap(true, floor) == 96);
    CHECK(TorrentService::peerCap(true, floor - 1) == 48);
    CHECK(TorrentService::kMaxPeers == MAX_PEERS);
}

TEST_CASE("seed cache: what is spare beside the stream, whole pieces, capped") {
    constexpr uint64_t MiB = 1024 * 1024;
    constexpr uint64_t taken = 144 * MiB;  // piece buffers, installer, reserve
    CHECK(TorrentService::seedCacheBytes(false, 100 * MiB, 4 * MiB, 0) == 0);
    CHECK(TorrentService::seedCacheBytes(false, taken + 10 * MiB, 4 * MiB, 0) == 8 * MiB);
    CHECK(TorrentService::seedCacheBytes(false, 4096 * MiB, 4 * MiB, 0) == 128 * MiB);
    CHECK(TorrentService::seedCacheBytes(true, 4096 * MiB, 4 * MiB, 0) == 32 * MiB);
    CHECK(TorrentService::seedCacheBytes(false, 4096 * MiB, 4 * MiB, 20 * MiB) == 20 * MiB);
    CHECK(TorrentService::seedCacheBytes(false, 4096 * MiB, 3 * MiB, 0) == 126 * MiB);
}

TEST_CASE("seeding: a Done torrent uploads; suspend closes it, resume opens it, clear and off wait for it") {
    const fs::path dir = fx::freshDir("equinox-torrent-seeding");
    Started started(dir);
    TorrentService& service = started.service;
    // A port free now: a refused dial means nobody listens on it.
    uint16_t port = 0;
    net_close(fx::Swarm::listener(port));
    service.setListenPort(port);
    service.setLiveSeeding(true);
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::writeFile(dir / "game.iso.part" / "game.iso", data.data(), data.size());
    const std::string info = fx::infoDict(data, "game.iso", kPiece);
    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));
    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()) == TorrentRefusal::None);
    const auto seeding = [] {
        const TorrentStatus s = status("game.iso");
        return s.state == TorrentState::Done && s.seeding;
    };
    REQUIRE(pump(seeding));
    const std::string id = status("game.iso").id;

    // A leecher gets a block of the file on the card.
    const auto leech = [&] {
        fx::Wire wire(fx::Wire::dial(port));
        std::string theirs, message;
        return wire.open() && wire.send(fx::Wire::handshake(hash, false)) && wire.read(68, theirs) &&
               wire.next(5, message) && wire.sendMessage("\x02") && wire.next(1, message) &&
               wire.request(0, 0, 16384) && wire.next(7, message) && message.size() == 9 + 16384 &&
               memcmp(message.data() + 9, data.data(), 16384) == 0;
    };
    const auto listening = [port] {
        const socket_t fd = fx::Wire::dial(port);
        if (fd == INVALID_SOCK) return false;
        net_close(fd);
        return true;
    };
    CHECK(leech());
    CHECK(pump([] { return status("game.iso").uploadedBytes >= 16384; }, 5));

    bool stopped = false;
    service.suspend([&stopped] { stopped = true; });
    REQUIRE(pump([&stopped] { return stopped; }));
    CHECK_FALSE(status("game.iso").seeding);
    CHECK(status("game.iso").uploadBps == 0);
    CHECK(state("game.iso") == TorrentState::Done);
    CHECK_FALSE(listening());

    service.resumeAll();
    REQUIRE(pump(seeding));
    CHECK(leech());

    SUBCASE("cleared: back once the seed is closed, the file free to go") {
        service.clear(id);
        CHECK_FALSE(listening());
        std::error_code ec;
        CHECK(fs::remove(dir / "game.iso", ec));
        CHECK_FALSE(ec);
    }
    SUBCASE("seeding turned off: closed, the torrent stays Done; on again, it seeds again") {
        service.setLiveSeeding(false);
        CHECK(pump([] { return !status("game.iso").seeding; }, 5));
        CHECK_FALSE(listening());
        CHECK(state("game.iso") == TorrentState::Done);

        service.setLiveSeeding(true);
        REQUIRE(pump(seeding));
        CHECK(leech());
    }
}

TEST_CASE("seeding: a Done torrent from the saved queue seeds; one whose files went does not") {
    const fs::path dir = fx::freshDir("equinox-torrent-seed-restored");
    uint16_t port = 0;
    net_close(fx::Swarm::listener(port));
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::vector<uint8_t> gone = fx::payload(kSize + 1);
    fx::writeFile(dir / "game.iso.part" / "game.iso", data.data(), data.size());
    fx::writeFile(dir / "gone.iso.part" / "gone.iso", gone.data(), gone.size());
    const std::string info = fx::infoDict(data, "game.iso", kPiece);
    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    {
        // Finished with seeding off: nothing seeds, the queue keeps both.
        Started started(dir);
        TorrentService& service = started.service;
        REQUIRE(service.submitTorrentFile(writeTorrent(dir, fx::torrent(data, "game.iso", kPiece)),
                                          dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(service.submitTorrentFile(writeTorrent(dir, fx::torrent(gone, "gone.iso", kPiece)),
                                          dir.generic_string()) == TorrentRefusal::None);
        REQUIRE(pump([] {
            return state("game.iso") == TorrentState::Done && state("gone.iso") == TorrentState::Done;
        }));
        CHECK_FALSE(status("game.iso").seeding);
        CHECK_FALSE(status("gone.iso").seeding);
    }
    // The last one finished, its file deleted outside the app.
    std::error_code ec;
    REQUIRE(fs::remove(dir / "gone.iso", ec));

    TorrentService& service = TorrentService::instance();
    service.setLiveSeeding(true);
    service.setListenPort(port);
    service.start((dir / "state").generic_string());
    REQUIRE(pump([] { return status("game.iso").seeding; }));
    CHECK(state("game.iso") == TorrentState::Done);
    CHECK(state("gone.iso") == TorrentState::Done);
    CHECK_FALSE(status("gone.iso").seeding);
    {
        fx::Wire wire(fx::Wire::dial(port));
        std::string theirs, message;
        CHECK((wire.open() && wire.send(fx::Wire::handshake(hash, false)) && wire.read(68, theirs) &&
               wire.next(5, message) && wire.sendMessage("\x02") && wire.next(1, message) &&
               wire.request(0, 0, 16384) && wire.next(7, message) && message.size() == 9 + 16384 &&
               memcmp(message.data() + 9, data.data(), 16384) == 0));
    }
    // The refused one is not tried again and again: game.iso keeps seeding.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(status("game.iso").seeding);
    CHECK_FALSE(status("gone.iso").seeding);
    service.shutdown();
    brls::runSync();
    service.setLiveSeeding(false);
    service.setListenPort(0);
}

TEST_CASE("seeding: a download that ends seeds at once, and a new one closes the seed") {
    const fs::path dir = fx::freshDir("equinox-torrent-seed-then");
    const std::vector<uint8_t> data = fx::payload(kSize);
    const std::vector<uint8_t> other = fx::payload(kSize + 1);
    fx::Swarm swarm(data, kPiece);
    fx::Swarm second(other, kPiece);
    Started started(dir);
    TorrentService& service = started.service;
    service.setLiveSeeding(true);
    const std::string first = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece, swarm.announceUrl()));
    REQUIRE(service.submitTorrentFile(first, dir.generic_string()) == TorrentRefusal::None);
    REQUIRE(pump([] { return status("game.iso").seeding; }));
    CHECK(state("game.iso") == TorrentState::Done);
    CHECK(fx::readFile(dir / "game.iso") == data);

    // Another download: the seed gives way to it.
    second.setBlockDelay(50);
    const std::string next =
        writeTorrent(dir, fx::torrent(other, "other.iso", kPiece, second.announceUrl()), "other.torrent");
    REQUIRE(service.submitTorrentFile(next, dir.generic_string()) == TorrentRefusal::None);
    // The seed closes before the download opens, in the same worker: once
    // the download has left the queue, the seed's close came first.
    REQUIRE(pump([] { return state("other.iso") != TorrentState::Queued; }));
    CHECK_FALSE(status("game.iso").seeding);
    REQUIRE(pump([] { return state("other.iso") == TorrentState::Done; }));
    // Only the last one seeds.
    REQUIRE(pump([] { return status("other.iso").seeding; }));
    CHECK_FALSE(status("game.iso").seeding);
}
