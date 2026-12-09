// The lock mode of a long download: what keeps it locked, what it shows, when
// it locks by itself, the held button that unlocks, and the backlight that
// always comes back. Fictitious names only.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "LockScreen.hpp"

#include <vector>

namespace {

using namespace lockscreen;

TorrentStatus torrent(const std::string& id, TorrentState state, uint64_t done = 0, uint64_t total = 0,
                      uint64_t bps = 0, uint32_t peers = 0) {
    TorrentStatus t;
    t.id = id;
    t.name = "Game " + id;
    t.state = state;
    t.bytesDone = done;
    t.bytesTotal = total;
    t.downBps = bps;
    t.peers = peers;
    return t;
}

InstallStatus install(const std::string& id, InstallState state, bool streamed = false, bool waiting = false) {
    InstallStatus i;
    i.id = id;
    i.name = "Game " + id;
    i.state = state;
    i.streamed = streamed;
    i.waiting = waiting;
    return i;
}

// A backlight that remembers what was asked, and can refuse.
class FakeBacklight : public Backlight {
  public:
    float value = 0.8f;
    bool autoOn = false;
    bool readFails = false, setFails = false;
    int sets = 0;

    bool brightness(float& v) override {
        if (readFails) return false;
        v = value;
        return true;
    }
    bool setBrightness(float v) override {
        sets++;
        if (setFails) return false;
        value = v;
        return true;
    }
    bool autoBrightness(bool& on) override {
        on = autoOn;
        return true;
    }
    bool setAutoBrightness(bool on) override {
        autoOn = on;
        return true;
    }
};

}  // namespace

TEST_CASE("busy: downloading, verifying or installing; finished (seeding) and a parked streamed install do not count") {
    CHECK_FALSE(busy({}, {}));
    CHECK(busy({torrent("a", TorrentState::Running)}, {}));
    CHECK(busy({torrent("a", TorrentState::Verifying)}, {}));
    CHECK(busy({torrent("a", TorrentState::FetchingInfo)}, {}));
    // A queue: the first done, the next Queued while its engine opens.
    CHECK(busy({torrent("a", TorrentState::Done), torrent("b", TorrentState::Queued)}, {}));
    CHECK(busy({torrent("a", TorrentState::Queued)}, {}));
    CHECK(pick({torrent("q", TorrentState::Queued), torrent("r", TorrentState::Running)}, {}).name == "Game r");
    CHECK(pick({torrent("q", TorrentState::Queued), torrent("r", TorrentState::Running)}, {}).others == 1);
    CHECK_FALSE(busy({torrent("a", TorrentState::Done)}, {}));
    CHECK_FALSE(busy({torrent("a", TorrentState::Paused)}, {}));
    CHECK_FALSE(busy({torrent("a", TorrentState::Done)}, {}));
    CHECK(busy({}, {install("a", InstallState::Running)}));
    CHECK(busy({}, {install("a", InstallState::Queued)}));
    CHECK_FALSE(busy({}, {install("a", InstallState::Queued, true)}));
    CHECK_FALSE(busy({}, {install("a", InstallState::Done)}));
    CHECK_FALSE(busy({}, {install("a", InstallState::Failed)}));
    CHECK_FALSE(busy({}, {install("a", InstallState::Interrupted)}));
}

TEST_CASE("pick: the running installation first, else the first download, with what is left") {
    // 300 of 1000 at 100 a second: 30%, 7 s left.
    const std::vector<TorrentStatus> torrents = {torrent("a", TorrentState::Done),
                                                 torrent("b", TorrentState::Running, 300, 1000, 100, 4),
                                                 torrent("c", TorrentState::Running, 0, 50, 0, 0)};
    Shown shown = pick(torrents, {});
    CHECK(shown.any);
    CHECK_FALSE(shown.install);
    CHECK(shown.name == "Game b");
    CHECK(shown.percent == 30);
    CHECK(shown.bps == 100);
    CHECK(shown.hasPeers);
    CHECK(shown.peers == 4);
    CHECK(shown.etaSec == 7);
    CHECK(shown.others == 1);

    // A streamed install of b runs: it is shown, with b's peers, and b is not
    // counted twice.
    InstallStatus inst = install("b", InstallState::Running, true);
    inst.bytesDone = 500;
    inst.bytesTotal = 2000;
    inst.writeBps = 250;
    shown = pick(torrents, {inst});
    CHECK(shown.install);
    CHECK(shown.name == "Game b");
    CHECK(shown.percent == 25);
    CHECK(shown.bps == 250);
    CHECK(shown.peers == 4);
    CHECK(shown.etaSec == 6);
    CHECK(shown.others == 1);

    // Waiting for bytes: the download is shown instead.
    inst.waiting = true;
    shown = pick(torrents, {inst});
    CHECK_FALSE(shown.install);

    // Nothing: nothing shown.
    CHECK_FALSE(pick({torrent("a", TorrentState::Done)}, {}).any);

    // A queued install alone: its name, no speed, no time.
    shown = pick({}, {install("q", InstallState::Queued)});
    CHECK(shown.any);
    CHECK(shown.install);
    CHECK(shown.bps == 0);
    CHECK(shown.etaSec == -1);
    CHECK_FALSE(shown.hasPeers);

    CHECK(percentOf(0, 0) == 0);
    CHECK(percentOf(999, 1000) == 99);
    CHECK(percentOf(2000, 1000) == 100);
    CHECK(etaOf(10, 10, 5) == -1);
    CHECK(etaOf(0, 10, 0) == -1);
}

TEST_CASE("idle: locks after the delay without input, only while eligible") {
    Idle idle;
    const int64_t minute = delayMs(1);
    CHECK(minute == 60000);
    CHECK(delayMs(0) == 0);
    CHECK_FALSE(idle.update(false, true, minute, 1000));
    CHECK_FALSE(idle.update(false, true, minute, 60999));
    CHECK(idle.update(false, true, minute, 61000));
    // Once, then counts again.
    CHECK_FALSE(idle.update(false, true, minute, 61100));

    // Any input starts over.
    Idle touched;
    touched.update(false, true, minute, 0);
    CHECK_FALSE(touched.update(true, true, minute, 50000));
    CHECK_FALSE(touched.update(false, true, minute, 100000));
    CHECK(touched.update(false, true, minute, 110000));

    // Another screen, nothing running, a stream: never, and the count starts over.
    Idle away;
    away.update(false, true, minute, 0);
    CHECK_FALSE(away.update(false, false, minute, 59000));
    CHECK_FALSE(away.update(false, true, minute, 60000));
    CHECK(away.update(false, true, minute, 119000));

    // Off in the settings: never.
    Idle off;
    for (int64_t t = 0; t < 1000000; t += 10000) CHECK_FALSE(off.update(false, true, delayMs(0), t));

    // A clock that goes back starts over.
    Idle back;
    back.update(false, true, minute, 100000);
    CHECK_FALSE(back.update(false, true, minute, 50000));
    CHECK_FALSE(back.update(false, true, minute, 100000));
    CHECK(back.update(false, true, minute, 110000));
}

TEST_CASE("hold: + held 2 s unlocks; the press that locked does not") {
    Hold hold;
    hold.reset();
    // Still held from the press that locked.
    CHECK_FALSE(hold.update(true, 0));
    CHECK_FALSE(hold.update(true, 5000));
    CHECK(hold.progress(5000) == 0);
    // Let go, then held again.
    CHECK_FALSE(hold.update(false, 5100));
    CHECK_FALSE(hold.update(true, 6000));
    CHECK(hold.progress(7000) == doctest::Approx(0.5f));
    CHECK_FALSE(hold.update(true, 7999));
    CHECK(hold.update(true, 8000));

    // Let go too early: starts over.
    Hold early;
    early.update(false, 0);
    early.update(true, 100);
    CHECK_FALSE(early.update(false, 1500));
    CHECK_FALSE(early.update(true, 1600));
    CHECK_FALSE(early.update(true, 3500));
    CHECK(early.update(true, 3600));
}

TEST_CASE("dimmer: down while wanted, back to the exact value, auto-brightness too") {
    FakeBacklight light;
    light.value = 0.62f;
    light.autoOn = true;
    {
        Dimmer dimmer(light);
        CHECK(dimmer.update(true) == Change::Dimmed);
        CHECK(light.value == doctest::Approx(kLowBrightness));
        CHECK_FALSE(light.autoOn);
        CHECK(dimmer.saved().brightness == doctest::Approx(0.62f));
        CHECK(dimmer.update(true) == Change::None);
        // Unlocked, HOME, the TV: back.
        CHECK(dimmer.update(false) == Change::Restored);
        CHECK(light.value == doctest::Approx(0.62f));
        CHECK(light.autoOn);
        CHECK(dimmer.update(false) == Change::None);
        // Down again, and the exit (the destructor) puts it back.
        CHECK(dimmer.update(true) == Change::Dimmed);
    }
    CHECK(light.value == doctest::Approx(0.62f));
    CHECK(light.autoOn);
}

TEST_CASE("dimmer: a backlight that refuses is said once per lock and left alone") {
    FakeBacklight light;
    light.readFails = true;
    Dimmer dimmer(light);
    CHECK(dimmer.update(true) == Change::Unavailable);
    CHECK(dimmer.update(true) == Change::None);
    CHECK(light.sets == 0);
    CHECK(dimmer.update(false) == Change::None);
    dimmer.newLock();
    CHECK(dimmer.update(true) == Change::Unavailable);

    // Read works, set fails: auto-brightness is put back as it was.
    FakeBacklight stuck;
    stuck.autoOn = true;
    stuck.setFails = true;
    Dimmer other(stuck);
    CHECK(other.update(true) == Change::Unavailable);
    CHECK(stuck.autoOn);
    CHECK_FALSE(other.dimmed());
}

TEST_CASE("after a crash: what to put back is kept, and put back only if untouched since") {
    Saved saved;
    saved.brightness = 0.75f;
    saved.autoOn = true;
    Saved back;
    REQUIRE(parseSaved(formatSaved(saved), back));
    CHECK(back.brightness == doctest::Approx(0.75f));
    CHECK(back.autoOn);

    saved.autoOn = false;
    REQUIRE(parseSaved(formatSaved(saved), back));
    CHECK_FALSE(back.autoOn);

    CHECK_FALSE(parseSaved("", back));
    CHECK_FALSE(parseSaved("x 1", back));
    CHECK_FALSE(parseSaved("1.5 1", back));
    CHECK_FALSE(parseSaved("-0.2 0", back));
    CHECK_FALSE(parseSaved("0.5", back));
    CHECK_FALSE(parseSaved("0.5 7", back));
    CHECK_FALSE(parseSaved("nan 1", back));

    Saved bright;
    bright.brightness = 0.8f;
    CHECK(shouldRecover(kLowBrightness, bright));
    CHECK_FALSE(shouldRecover(0.4f, bright));
    Saved dim;
    dim.brightness = 0.1f;
    CHECK(shouldRecover(0.1f, dim));
    CHECK_FALSE(shouldRecover(kLowBrightness, dim));
}

TEST_CASE("dimmer: about a fifth of the light, never above what the user had") {
    CHECK(kLowBrightness >= 0.2f);
    CHECK(kLowBrightness <= 0.25f);
    CHECK(lockedBrightness(1.0f) == doctest::Approx(kLowBrightness));
    CHECK(lockedBrightness(0.1f) == doctest::Approx(0.1f));
    CHECK(lockedBrightness(0.0f) == doctest::Approx(0.0f));

    FakeBacklight light;
    light.value = 0.12f;
    light.autoOn = false;
    {
        Dimmer dimmer(light);
        CHECK(dimmer.update(true) == Change::Dimmed);
        CHECK(light.value == doctest::Approx(0.12f));  // theirs, already lower
    }
    CHECK(light.value == doctest::Approx(0.12f));
}
