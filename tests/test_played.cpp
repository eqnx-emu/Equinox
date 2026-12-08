#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "Played.hpp"

#include <jansson.h>

#include <ctime>

using Order = std::vector<size_t>;

static int64_t at(int year, int month, int day, int hour, int minute = 0) {
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_isdst = -1;
    return std::mktime(&t);
}

TEST_CASE("the latest first, never opened last and in their order") {
    CHECK(playOrder({{0}, {50}, {0}, {90}, {70}}, 100) == Order{3, 4, 1, 0, 2});
    CHECK(playOrder({{0}, {0}, {0}}, 100) == Order{0, 1, 2});
    CHECK(playOrder({{50}, {50}}, 100) == Order{0, 1});
    CHECK(playOrder({}, 100).empty());
}

TEST_CASE("a running game goes before all") {
    CHECK(playOrder({{90}, {0, true}, {95}}, 100) == Order{1, 2, 0});
    CHECK(playOrder({{10, true}, {0, true}}, 100) == Order{0, 1});
}

TEST_CASE("a date still to come does not stay first") {
    CHECK(playOrder({{0}, {5000}, {90}}, 100) == Order{2, 1, 0});
}

TEST_CASE("days by the calendar") {
    const int64_t now = at(2026, 12, 5, 0, 10);
    CHECK(daysSince(now, now) == 0);
    CHECK(daysSince(at(2026, 12, 5, 0, 1), now) == 0);
    CHECK(daysSince(at(2026, 12, 4, 23, 59), now) == 1);
    CHECK(daysSince(at(2026, 11, 30, 12), now) == 5);
    CHECK(daysSince(at(2026, 11, 5, 23), now) == 30);
    CHECK(!daysSince(at(2026, 11, 4, 23), now));
    CHECK(!daysSince(now + 60, now));
    CHECK(!daysSince(0, now));
}

TEST_CASE("time played: minutes under an hour, whole hours from one on") {
    CHECK(!playTime(0));
    CHECK(!playTime(59));
    CHECK(playTime(60)->amount == 1);
    CHECK(!playTime(60)->hours);
    CHECK(playTime(59 * 60 + 59)->amount == 59);
    CHECK(playTime(60 * 60)->hours);
    CHECK(playTime(60 * 60)->amount == 1);
    CHECK(playTime(12 * 60 * 60 + 59 * 60)->amount == 12);
}

TEST_CASE("the stream's clock counts only while on") {
    PlayClock clock;
    CHECK(clock.seconds(1000) == 0);
    clock.count(true, 1000);
    CHECK(clock.seconds(61000) == 60);
    clock.count(false, 61000); // the menu opens
    CHECK(clock.seconds(500000) == 60);
    clock.count(false, 600000); // still off: nothing changes
    clock.count(true, 700000);
    clock.count(true, 710000); // already on: it keeps the first start
    CHECK(clock.seconds(730000) == 90);
    clock.count(false, 730000);
    CHECK(clock.seconds(990000) == 90);
}

TEST_CASE("a console game counts from its opening to now while in focus and awake") {
    using E = FocusEvent;
    const int64_t t = 1700000000;
    CHECK(activeSeconds({}, t, t + 2700) == 2700);
    // The HOME Menu for 10 minutes, then back.
    CHECK(activeSeconds({{E::Out, t + 600}, {E::In, t + 1200}}, t, t + 2700) == 2100);
    // Asleep for 8 hours, back in focus on waking, with or without an out of
    // focus first, and however many power events it logs.
    const int64_t woke = t + 600 + 8 * 3600;
    CHECK(activeSeconds({{E::Power, t + 600}, {E::Power, woke}, {E::In, woke}}, t, woke + 600) == 1200);
    CHECK(activeSeconds({{E::Out, t + 600}, {E::Power, t + 601}, {E::Power, woke}, {E::In, woke}}, t, woke + 600) ==
          1200);
    CHECK(activeSeconds({{E::Power, t + 600}, {E::Power, t + 601}, {E::Power, woke}, {E::Power, woke + 1},
                         {E::In, woke + 2}},
                        t, woke + 602) == 1200);
    // Woke without a focus event: nothing after the sleep counts, rather than
    // the sleep itself.
    CHECK(activeSeconds({{E::Power, t + 600}, {E::Power, woke}}, t, woke + 600) == 600);
    CHECK(activeSeconds({{E::Power, t + 600}}, t, woke) == 600);
    // Out of focus when it slept, still out after the wake: only the start counts.
    CHECK(activeSeconds({{E::Out, t + 600}, {E::Power, t + 700}, {E::Power, t + 800}}, t, t + 5000) == 600);
    // Out of focus to the end (left from the HOME Menu): nothing after it counts.
    CHECK(activeSeconds({{E::Out, t + 600}}, t, t + 5000) == 600);
    CHECK(activeSeconds({{E::In, t + 600}}, t, t + 1000) == 1000); // already in focus
}

TEST_CASE("a console game's time is none when the console's log does not fit") {
    using E = FocusEvent;
    const int64_t t = 1700000000;
    CHECK(activeSeconds({}, 0, t) == 0);     // never opened from here
    CHECK(activeSeconds({}, t, t - 1) == 0); // the clock went back
    CHECK(activeSeconds({{E::Out, t + 600}, {E::In, t + 500}}, t, t + 900) == 0); // out of order
    CHECK(activeSeconds({{E::Out, t - 5}}, t, t + 900) == 0);   // before the opening
    CHECK(activeSeconds({{E::Out, t + 901}}, t, t + 900) == 0); // after now
    CHECK(activeSeconds({}, t, t + 24 * 3600) == 24 * 3600);
    CHECK(activeSeconds({}, t, t + 24 * 3600 + 1) == 0); // more than a day in the game
    CHECK(activeSeconds({{E::Power, t + 3600}, {E::Power, t + 40 * 3600}, {E::In, t + 40 * 3600}}, t,
                        t + 41 * 3600) == 2 * 3600);
}

TEST_CASE("a settings file from before time played keeps its dates") {
    json_t* settings = json_loads(R"({"local_played": {"snes": {"Zelda.sfc": 1700000000, "bad": "x"},
                                                     "pc": {"host|1": 1700000500}}})",
                                  0, nullptr);
    REQUIRE(settings);
    PlayMap when, seconds;
    readPlayMap(json_object_get(settings, "local_played"), when);
    readPlayMap(json_object_get(settings, "local_play_seconds"), seconds);
    CHECK(when["snes"]["Zelda.sfc"] == 1700000000);
    CHECK(when["pc"]["host|1"] == 1700000500);
    CHECK(when["snes"].count("bad") == 0);
    CHECK(seconds.empty());
    json_decref(settings);
}

TEST_CASE("time played is saved and read back, and adds up") {
    PlayMap seconds;
    seconds["gba"]["Metroid.gba"] = 3600;
    seconds["gba"]["Metroid.gba"] += 1800;
    json_t* written = writePlayMap(seconds);
    PlayMap read;
    readPlayMap(written, read);
    CHECK(read == seconds);
    CHECK(read["gba"]["Metroid.gba"] == 5400);
    json_decref(written);
}
