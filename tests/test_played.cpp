#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "Played.hpp"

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
