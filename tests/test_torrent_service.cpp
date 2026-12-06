#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "torrent_fixtures.hpp"

#include "torrent/core/util.h"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <chrono>
#include <thread>

namespace fx = torrent_fixtures;
namespace fs = std::filesystem;

namespace {

constexpr size_t kPiece = 32 * 1024;
constexpr size_t kSize = 3 * kPiece + 5000;

// Plays the UI thread until `done` holds.
bool pump(const std::function<bool()>& done, int seconds = 20) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    for (;;) {
        brls::runSync();
        if (done()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::string writeTorrent(const fs::path& dir, const std::string& text) {
    const fs::path file = dir / "test.torrent";
    fx::writeFile(file, text.data(), text.size());
    return file.generic_string();
}

struct Started {
    TorrentService& service = TorrentService::instance();
    Started() { service.start(); }
    ~Started() {
        const std::string id = service.snapshot().id;
        if (!id.empty()) {
            service.cancel(id);
            pump([this] { return service.snapshot().id.empty(); });
        }
        service.shutdown();
        brls::runSync();
    }
};

TorrentState state() { return TorrentService::instance().snapshot().state; }

}  // namespace

TEST_CASE("suspend: counted, and `stopped` comes once nothing runs") {
    TorrentService& service = TorrentService::instance();

    // Not started: nothing to stop.
    bool early = false;
    service.suspend([&early] { early = true; });
    CHECK(early);
    CHECK(service.suspended());
    service.resumeAll();
    CHECK_FALSE(service.suspended());

    Started started;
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

TEST_CASE("submit: only a usable single-file torrent") {
    Started started;
    TorrentService& service = started.service;
    const fs::path dir = fx::freshDir("equinox-torrent-submit");
    const std::string dest = (dir / "out").generic_string();
    const std::vector<uint8_t> data = fx::payload(kSize);

    CHECK_FALSE(service.submitTorrentFile((dir / "missing.torrent").generic_string(), dest));
    CHECK_FALSE(service.submitTorrentFile(writeTorrent(dir, "not a torrent"), dest));
    CHECK_FALSE(service.submitTorrentFile(writeTorrent(dir, fx::torrent(data, "a.iso", kPiece, "")),
                                          dest));
    const std::string multi =
        "d8:announce13:http://x.test4:infod5:filesld6:lengthi5e4:pathl1:aeee4:name3:dir"
        "12:piece lengthi32768e6:pieces20:01234567890123456789ee";
    CHECK_FALSE(service.submitTorrentFile(writeTorrent(dir, multi), dest));
    const size_t large = static_cast<size_t>(TorrentService::kMaxPieceLength) * 2;
    CHECK_FALSE(service.submitTorrentFile(writeTorrent(dir, fx::torrent(data, "a.iso", large)),
                                          dest));

    fs::create_directories(dir / "out");
    fx::writeFile(dir / "out" / "a.iso", "x", 1);
    CHECK_FALSE(service.submitTorrentFile(writeTorrent(dir, fx::torrent(data, "a.iso", kPiece)),
                                          dest));
    CHECK(service.snapshot().id.empty());
    fs::remove_all(dir);
}

TEST_CASE("a whole partial file is verified, renamed and reported Done") {
    Started started;
    TorrentService& service = started.service;
    const fs::path dir = fx::freshDir("equinox-torrent-done");
    const std::vector<uint8_t> data = fx::payload(kSize);
    fx::writeFile(dir / "game.iso.part", data.data(), data.size());
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));

    std::vector<TorrentEvent> events;
    const int token = service.subscribe([&events](const TorrentEvent& e) { events.push_back(e); });

    REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()));
    CHECK_FALSE(service.submitTorrentFile(torrent, dir.generic_string()));  // one at a time
    const TorrentStatus queued = service.snapshot();
    CHECK(queued.id.size() == 40);
    CHECK(queued.name == "game.iso");
    CHECK(queued.bytesTotal == kSize);
    CHECK(queued.piecesTotal == 4);

    REQUIRE(pump([] { return state() == TorrentState::Done; }));
    brls::runSync();
    const TorrentStatus done = service.snapshot();
    CHECK(done.piecesDone == 4);
    CHECK(done.bytesDone == kSize);
    CHECK(done.error.empty());
    CHECK(fx::readFile(dir / "game.iso") == data);
    CHECK_FALSE(fs::exists(dir / "game.iso.part"));
    CHECK_FALSE(fs::exists(dir / "game.iso.part.bitfield"));
    REQUIRE_FALSE(events.empty());
    CHECK(events.front().status.state == TorrentState::Queued);
    CHECK(events.back().status.state == TorrentState::Done);
    CHECK(events.size() < 20);  // aggregated, not one per block

    // Done makes room for the next one; cancelling it keeps the file.
    service.cancel(done.id);
    REQUIRE(pump([&events] { return events.back().removed; }));
    CHECK(service.snapshot().id.empty());
    CHECK(fs::exists(dir / "game.iso"));

    service.unsubscribe(token);
    fs::remove_all(dir);
}

TEST_CASE("suspend and pause stop the engine; the checkpoint resumes it") {
    const fs::path dir = fx::freshDir("equinox-torrent-suspend");
    const std::vector<uint8_t> data = fx::payload(kSize);
    // Pieces 0 and 3 only.
    std::vector<uint8_t> disk(kSize, 0);
    std::copy(data.begin(), data.begin() + kPiece, disk.begin());
    std::copy(data.begin() + 3 * kPiece, data.end(), disk.begin() + 3 * kPiece);
    fx::writeFile(dir / "game.iso.part", disk.data(), disk.size());
    const std::string torrent = writeTorrent(dir, fx::torrent(data, "game.iso", kPiece));
    TorrentService& service = TorrentService::instance();
    auto downloading = [&service] {
        const TorrentStatus s = service.snapshot();
        return s.state == TorrentState::Running && s.piecesDone == 2;
    };

    {
        Started started;
        REQUIRE(service.submitTorrentFile(torrent, dir.generic_string()));
        const std::string id = service.snapshot().id;
        REQUIRE(pump(downloading));
        CHECK(service.snapshot().bytesDone == kPiece + 5000);

        bool stopped = false;
        service.suspend([&stopped] { stopped = true; });
        REQUIRE(pump([&stopped] { return stopped; }));
        CHECK(state() == TorrentState::Queued);
        CHECK(fs::exists(dir / "game.iso.part.bitfield"));
        // While suspended nothing starts.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(state() == TorrentState::Queued);

        // The saved bitfield is trusted on the way back: a rescan would lose
        // the piece damaged here. (The pass before completion catches it.)
        disk[10] ^= 0xFF;
        fx::writeFile(dir / "game.iso.part", disk.data(), disk.size());
        service.resumeAll();
        REQUIRE(pump(downloading));

        service.pause(id);
        CHECK(state() == TorrentState::Paused);
        service.pause("someone else");
        service.resume("someone else");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        brls::runSync();
        CHECK(state() == TorrentState::Paused);
        service.resume(id);
        REQUIRE(pump(downloading));

        // Shutdown checkpoints and joins; the torrent waits for the next start.
        service.shutdown();
        CHECK(state() == TorrentState::Queued);
        service.start();
        REQUIRE(pump(downloading));

        std::vector<TorrentEvent> events;
        const int token =
            service.subscribe([&events](const TorrentEvent& e) { events.push_back(e); });
        service.cancel(id);
        REQUIRE(pump([&events] { return !events.empty() && events.back().removed; }));
        service.unsubscribe(token);
        CHECK(service.snapshot().id.empty());
        CHECK_FALSE(fs::exists(dir / "game.iso.part"));
        CHECK_FALSE(fs::exists(dir / "game.iso.part.bitfield"));
    }
    fs::remove_all(dir);
}
