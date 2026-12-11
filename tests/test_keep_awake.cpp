// Whether the console is kept from sleeping on its own, and what it had is put back.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "KeepAwake.hpp"

#include <string>
#include <vector>

namespace {

using keepawake::Change;

TorrentStatus torrent(TorrentState state, bool seeding = false) {
    TorrentStatus status;
    status.state = state;
    status.seeding = seeding;
    return status;
}

InstallStatus waiting() {
    InstallStatus status;
    status.state = InstallState::Running;
    status.streamed = true;
    status.waiting = true;
    return status;
}

InstallStatus install(InstallState state, bool streamed = false) {
    InstallStatus status;
    status.state = state;
    status.streamed = streamed;
    return status;
}

emu::DlGroup group(emu::DlKind kind, size_t running, size_t queued = 0) {
    emu::DlGroup g;
    g.kind = kind;
    g.running = running;
    g.queued = queued;
    return g;
}

bool wanted(const std::vector<emu::DlGroup>& groups, const std::vector<TorrentStatus>& torrents,
            const std::vector<InstallStatus>& installs, bool suspended = false) {
    emu::DlOverview overview;
    overview.groups = groups;
    return keepawake::wanted(keepawake::active(overview, torrents, installs), suspended);
}

// Plays the console: what auto-sleep is, and every call made.
struct FakeApplet : keepawake::Applet {
    bool disabled = false;
    bool failRead = false, failSet = false;
    bool failBoost = false;
    bool boost = false;
    bool media = false, failMedia = false;
    int reads = 0, sets = 0, reports = 0, boosts = 0, mediaCalls = 0;
    std::vector<bool> setTo;

    bool autoSleepDisabled(bool& out) override {
        reads++;
        if (failRead)
            return false;
        out = disabled;
        return true;
    }
    bool setAutoSleepDisabled(bool value) override {
        sets++;
        if (failSet)
            return false;
        setTo.push_back(value);
        disabled = value;
        return true;
    }
    bool reportUserActive() override {
        reports++;
        return true;
    }
    bool setCpuBoost(bool on) override {
        boosts++;
        if (failBoost)
            return false;
        boost = on;
        return true;
    }
    bool setMediaPlaying(bool on) override {
        mediaCalls++;
        if (failMedia)
            return false;
        media = on;
        return true;
    }
};

}  // namespace

TEST_CASE("keep awake: which states keep the console awake") {
    struct Row {
        const char* what;
        std::vector<emu::DlGroup> groups;
        std::vector<TorrentStatus> torrents;
        std::vector<InstallStatus> installs;
        bool suspended;
        bool awake;
    };
    const std::vector<Row> rows = {
        {"nothing", {}, {}, {}, false, false},
        {"a torrent downloads", {}, {torrent(TorrentState::Running)}, {}, false, true},
        {"a torrent checks its pieces", {}, {torrent(TorrentState::Verifying)}, {}, false, true},
        {"a magnet asks for its file list", {}, {torrent(TorrentState::FetchingInfo)}, {}, false, true},
        {"a torrent only shares", {}, {torrent(TorrentState::Done, true)}, {}, false, false},
        {"a torrent is done", {}, {torrent(TorrentState::Done)}, {}, false, false},
        {"a torrent is paused", {}, {torrent(TorrentState::Paused)}, {}, false, false},
        {"a torrent failed", {}, {torrent(TorrentState::Failed)}, {}, false, false},
        {"a torrent waits for a choice", {}, {torrent(TorrentState::Choosing)}, {}, false, false},
        {"an install runs", {}, {}, {install(InstallState::Running)}, false, true},
        {"an install from the card is next", {}, {}, {install(InstallState::Queued)}, false, true},
        {"a stream install waits for its torrent",
         {},
         {torrent(TorrentState::Running)},
         {install(InstallState::Queued, true)},
         false,
         true},
        {"a stream install parked: its torrent paused",
         {},
         {torrent(TorrentState::Paused)},
         {install(InstallState::Queued, true)},
         false,
         false},
        {"a stream install parked: its torrent failed",
         {},
         {torrent(TorrentState::Failed)},
         {install(InstallState::Queued, true)},
         false,
         false},
        {"a stream install runs", {}, {}, {install(InstallState::Running, true)}, false, true},
        {"an install is done", {}, {}, {install(InstallState::Done)}, false, false},
        {"an install failed", {}, {}, {install(InstallState::Failed)}, false, false},
        {"an install was interrupted", {}, {}, {install(InstallState::Interrupted)}, false, false},
        {"an emulator downloads", {group(emu::DlKind::Runner, 1)}, {}, {}, false, true},
        {"the app update downloads", {group(emu::DlKind::AppUpdate, 1)}, {}, {}, false, true},
        {"covers download", {group(emu::DlKind::Cover, 3)}, {}, {}, false, false},
        {"shares while another downloads",
         {},
         {torrent(TorrentState::Done, true), torrent(TorrentState::Running)},
         {},
         false,
         true},
        {"a stream has the console", {}, {torrent(TorrentState::Running)}, {install(InstallState::Running)}, true,
         false},
    };
    for (const Row& row : rows) {
        CAPTURE(std::string(row.what));
        CHECK(wanted(row.groups, row.torrents, row.installs, row.suspended) == row.awake);
    }
}

TEST_CASE("keep awake: turns auto-sleep off, then puts back what was there") {
    for (const bool before : {false, true}) {
        CAPTURE(before);
        FakeApplet applet;
        applet.disabled = before;
        {
            keepawake::Guard guard(applet);
            CHECK(guard.update(false, 0) == Change::None);
            CHECK(applet.sets == 0);

            CHECK(guard.update(true, 1000) == Change::On);
            CHECK(applet.disabled);
            CHECK(guard.held());
            // Held: asked once, set once.
            CHECK(guard.update(true, 2000) == Change::None);
            CHECK(applet.reads == 1);
            CHECK(applet.sets == 1);

            CHECK(guard.update(false, 3000) == Change::Off);
            CHECK(applet.disabled == before);
            CHECK_FALSE(guard.held());
            CHECK(guard.update(false, 4000) == Change::None);

            // Again: what the console has now is what goes back.
            CHECK(guard.update(true, 5000) == Change::On);
            CHECK(applet.reads == 2);
        }
        // Gone while held, as at the exit: put back.
        CHECK(applet.disabled == before);
        CHECK(applet.setTo == std::vector<bool>{true, before, true, before});
    }
}

TEST_CASE("keep awake: the screen is told the user is there every 15 s") {
    FakeApplet applet;
    keepawake::Guard guard(applet);
    guard.update(true, 100000);
    CHECK(applet.reports == 1);
    guard.update(true, 101000);
    guard.update(true, 114999);
    CHECK(applet.reports == 1);
    guard.update(true, 115000);
    CHECK(applet.reports == 2);
    // A clock that went back does not stop it.
    guard.update(true, 50);
    CHECK(applet.reports == 3);
    // Off: not told any more; on again: told at once.
    guard.update(false, 60);
    guard.update(true, 70);
    CHECK(applet.reports == 4);
}

TEST_CASE("keep awake: a call that fails changes nothing and is tried again") {
    FakeApplet applet;
    keepawake::Guard guard(applet);

    applet.failRead = true;
    CHECK(guard.update(true, 0) == Change::Unavailable);
    CHECK_FALSE(guard.held());
    CHECK(applet.sets == 0);  // what was there is unknown: not touched
    CHECK(applet.reports == 1);  // the screen is kept on all the same
    CHECK(guard.update(true, 500) == Change::None);  // said once
    applet.failRead = false;

    applet.failSet = true;
    CHECK(guard.update(true, 1000) == Change::None);
    CHECK_FALSE(guard.held());
    CHECK(guard.update(false, 1100) == Change::None);
    CHECK(guard.update(true, 1200) == Change::Unavailable);  // wanted again: said again
    applet.failSet = false;

    CHECK(guard.update(true, 2000) == Change::On);
    CHECK(applet.disabled);

    applet.failSet = true;
    CHECK(guard.release() == Change::None);
    CHECK(guard.held());  // still to put back
    applet.failSet = false;
    CHECK(guard.update(false, 3000) == Change::Off);
    CHECK_FALSE(applet.disabled);
}

TEST_CASE("keep awake: the processor is boosted only while an install runs") {
    struct Row {
        const char* what;
        std::vector<InstallStatus> installs;
        bool suspended;
        bool boost;
    };
    const std::vector<Row> rows = {
        {"nothing", {}, false, false},
        {"an install runs", {install(InstallState::Running)}, false, true},
        {"a stream install waits for its torrent's bytes", {waiting()}, false, true},
        {"an install is next", {install(InstallState::Queued)}, false, false},
        {"an install is done", {install(InstallState::Done)}, false, false},
        {"an install failed", {install(InstallState::Failed)}, false, false},
        {"an install was interrupted", {install(InstallState::Interrupted)}, false, false},
        {"one done, one runs", {install(InstallState::Done), install(InstallState::Running)}, false, true},
        {"a stream or a game has the console", {install(InstallState::Running)}, true, false},
    };
    for (const Row& row : rows) {
        CAPTURE(std::string(row.what));
        CHECK(keepawake::boostWanted(row.installs, row.suspended) == row.boost);
    }
    // A download, or sharing, alone: no install in the list, no boost.
    CHECK_FALSE(keepawake::boostWanted({}, false));
}

TEST_CASE("keep awake: the boost goes on, off, and off at the exit") {
    FakeApplet applet;
    {
        keepawake::Guard guard(applet);
        CHECK(guard.boost(false, 0) == Change::None);
        CHECK(applet.boosts == 0);
        CHECK(guard.boost(true, 0) == Change::On);
        CHECK(applet.boost);
        CHECK(guard.boost(true, 0) == Change::None);
        CHECK(applet.boosts == 1);
        CHECK(guard.boost(false, 4999) == Change::None);
        CHECK(applet.boost);
        CHECK(guard.boost(false, 5000) == Change::Off);
        CHECK_FALSE(applet.boost);

        // A failed call: nothing changes, tried again.
        applet.failBoost = true;
        CHECK(guard.boost(true, 0) == Change::Unavailable);
        CHECK_FALSE(guard.boosted());
        applet.failBoost = false;
        CHECK(guard.boost(true, 0) == Change::On);
        applet.failBoost = true;
        CHECK(guard.releaseBoost() == Change::None);
        CHECK(guard.boosted());
        applet.failBoost = false;
        // The boost and auto-sleep are apart.
        CHECK(guard.update(true, 0) == Change::On);
        CHECK(guard.update(false, 1) == Change::Off);
        CHECK(guard.boosted());
        CHECK(applet.boost);
    }
    // Gone while boosted, as at the exit: back to normal.
    CHECK_FALSE(applet.boost);
}

TEST_CASE("keep awake: the boost is set again every 15 s, and a failure is said once") {
    FakeApplet applet;
    keepawake::Guard guard(applet);
    CHECK(guard.boost(true, 1000) == Change::On);
    CHECK(applet.boosts == 1);
    applet.boost = false;  // the system put it back
    CHECK(guard.boost(true, 15999) == Change::None);
    CHECK(applet.boosts == 1);
    CHECK(guard.boost(true, 16000) == Change::None);
    CHECK(applet.boosts == 2);
    CHECK(applet.boost);
    CHECK(guard.boost(false, 22000) == Change::Off);

    applet.failBoost = true;
    CHECK(guard.boost(true, 23000) == Change::Unavailable);
    CHECK(guard.boost(true, 24000) == Change::None);
    CHECK(guard.boost(false, 25000) == Change::None);
    CHECK(guard.boost(true, 26000) == Change::Unavailable);
    applet.failBoost = false;
    CHECK(guard.boost(true, 27000) == Change::On);
}

// "Install while downloading": the install waits for the torrent between almost
// every block, and is not Running for a moment between two packages. Looked at
// once a second for 10 minutes, with gaps up to 4 s: one On, one Off at the end.
TEST_CASE("keep awake: the boost goes on once and off once, not at every pause") {
    FakeApplet applet;
    keepawake::Guard guard(applet);
    int ons = 0, offs = 0;
    int64_t now = 0;
    for (int second = 0; second < 600; ++second, now += 1000) {
        const bool gap = second % 37 >= 33;  // 4 s between packages
        std::vector<InstallStatus> installs = {gap ? install(InstallState::Queued)
                                                   : second % 2 ? waiting() : install(InstallState::Running)};
        const Change change = guard.boost(keepawake::boostWanted(installs, false), now);
        ons += change == Change::On;
        offs += change == Change::Off;
    }
    CHECK(ons == 1);
    CHECK(offs == 0);
    CHECK(applet.boost);
    // Done: off once, 5 s later.
    for (int second = 0; second < 10; ++second, now += 1000) {
        const Change change = guard.boost(keepawake::boostWanted({install(InstallState::Done)}, false), now);
        ons += change == Change::On;
        offs += change == Change::Off;
    }
    CHECK(ons == 1);
    CHECK(offs == 1);
    CHECK_FALSE(applet.boost);
    // A stream or a game: at once, as frame() does.
    CHECK(guard.boost(true, now) == Change::On);
    CHECK(guard.releaseBoost() == Change::Off);
    CHECK_FALSE(applet.boost);
}

// frame() writes the log to the card when one fewer task is under way.
TEST_CASE("keep awake: the tasks under way, for the log at the end of each") {
    streamwarn::Active active;
    CHECK(keepawake::tasks(active, {}) == 0);
    active.downloads = 2;
    CHECK(keepawake::tasks(active, {}) == 2);
    const std::vector<InstallStatus> installs = {install(InstallState::Running), install(InstallState::Queued),
                                                 install(InstallState::Done), install(InstallState::Failed),
                                                 install(InstallState::Interrupted)};
    CHECK(keepawake::tasks(active, installs) == 4);
    // The download ends, its install goes on: one fewer.
    active.downloads = 1;
    CHECK(keepawake::tasks(active, installs) == 3);
}

TEST_CASE("keep awake: the media plays only while a stream is in front") {
    CHECK(keepawake::playing(true, true));
    CHECK_FALSE(keepawake::playing(true, false));
    CHECK_FALSE(keepawake::playing(false, true));
    CHECK_FALSE(keepawake::playing(false, false));
}

TEST_CASE("keep awake: the media is set on, again every 15 s, and off at the end") {
    FakeApplet applet;
    keepawake::Guard guard(applet);
    CHECK(guard.media(true, 1000) == Change::On);
    CHECK(applet.media);
    CHECK(applet.mediaCalls == 1);
    applet.media = false;  // the system put it back
    CHECK(guard.media(true, 15999) == Change::None);
    CHECK(applet.mediaCalls == 1);
    CHECK(guard.media(true, 16000) == Change::None);
    CHECK(applet.mediaCalls == 2);
    CHECK(applet.media);
    CHECK(guard.media(false, 17000) == Change::Off);
    CHECK_FALSE(applet.media);
    CHECK(applet.mediaCalls == 3);
    // Already off: nothing to say, nothing to call.
    CHECK(guard.media(false, 18000) == Change::None);
    CHECK(applet.mediaCalls == 3);
}

TEST_CASE("keep awake: a media failure is said once, and recovery is said") {
    FakeApplet applet;
    keepawake::Guard guard(applet);
    applet.failMedia = true;
    CHECK(guard.media(true, 1000) == Change::Unavailable);
    CHECK(guard.media(true, 2000) == Change::None);
    CHECK_FALSE(guard.mediaOn());
    CHECK(guard.media(false, 3000) == Change::None);
    CHECK(guard.media(true, 4000) == Change::Unavailable);
    applet.failMedia = false;
    CHECK(guard.media(true, 5000) == Change::On);
    CHECK(applet.media);
    CHECK(guard.mediaOn());
}

TEST_CASE("keep awake: the media goes off when the guard goes, as at the exit") {
    FakeApplet applet;
    {
        keepawake::Guard guard(applet);
        CHECK(guard.media(true, 1000) == Change::On);
        CHECK(applet.media);
    }
    CHECK_FALSE(applet.media);
}
