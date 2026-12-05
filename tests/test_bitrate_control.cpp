#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <algorithm>

#include "BitrateControl.hpp"

TEST_CASE("two bad seconds in a row cut the bitrate by a fifth") {
    BitrateControl control(10000, 3000);
    CHECK(control.second(0, 5) == 0);
    CHECK(control.second(3, 5) == 0);
    CHECK(control.second(3, 5) == 8000);
    CHECK(control.second(0, 5) == 0);
}

TEST_CASE("a round trip 30 ms above the best one counts as bad") {
    BitrateControl control(10000, 3000);
    control.second(0, 10);
    CHECK(control.second(0, 40) == 0);
    CHECK(control.second(0, 41) == 0);
    CHECK(control.second(0, 41) == 8000);
}

TEST_CASE("ten good seconds raise it by 5%, up to the user's choice") {
    BitrateControl control(10000, 3000);
    control.second(5, 1);
    control.second(5, 1);
    REQUIRE(control.current() == 8000);
    for (int i = 0; i < 9; i++)
        CHECK(control.second(0, 1) == 0);
    CHECK(control.second(0, 1) == 8400);
    for (int i = 0; i < 40; i++)
        control.second(0, 1);
    CHECK(control.current() == 10000);
}

TEST_CASE("never below the floor") {
    BitrateControl control(10000, 7000);
    for (int i = 0; i < 20; i++)
        control.second(10, 1);
    CHECK(control.current() == 7000);
}

TEST_CASE("a floor above the user's choice keeps the user's choice") {
    BitrateControl control(3000, 5000);
    for (int i = 0; i < 4; i++)
        CHECK(control.second(10, 1) == 0);
    CHECK(control.current() == 3000);
}

TEST_CASE("a round trip that stays higher costs one cut") {
    BitrateControl control(10000, 3000);
    control.second(0, 5);
    int lowest = 10000;
    for (int i = 0; i < 30; i++) {
        control.second(0, 60);
        lowest = std::min(lowest, control.current());
    }
    CHECK(lowest == 8000);
    CHECK(control.current() > 8000);
}

TEST_CASE("a round trip coming slowly down after a peak costs one cut") {
    BitrateControl control(10000, 3000);
    control.second(0, 5);
    control.second(0, 200);
    REQUIRE(control.second(0, 200) == 8000);
    int lowest = 8000;
    for (uint32_t rtt = 190; rtt > 5; rtt -= 10) {
        for (int i = 0; i < 2; i++) {
            control.second(0, rtt);
            lowest = std::min(lowest, control.current());
        }
    }
    CHECK(lowest == 8000);
}

TEST_CASE("one dip of the round trip after a cut doesn't cost another") {
    BitrateControl control(10000, 3000);
    control.second(0, 5);
    control.second(0, 91);
    REQUIRE(control.second(0, 91) == 8000);
    control.second(0, 40);
    int lowest = 8000;
    for (int i = 0; i < 20; i++) {
        control.second(0, 75);
        lowest = std::min(lowest, control.current());
    }
    CHECK(lowest == 8000);
}

TEST_CASE("after a cut, a round trip rising further or coming back cuts again") {
    BitrateControl control(10000, 3000);
    control.second(0, 5);
    control.second(0, 60);
    REQUIRE(control.second(0, 60) == 8000);
    CHECK(control.second(0, 91) == 0);
    CHECK(control.second(0, 91) == 6400);
    for (int i = 0; i < 3; i++)
        control.second(0, 5);
    control.second(0, 60);
    CHECK(control.second(0, 60) == 5120);
}

TEST_CASE("a failed request puts it back on what the host encodes at") {
    BitrateControl control(10000, 3000);
    control.second(5, 1);
    REQUIRE(control.second(5, 1) == 8000);
    control.answered(0, 10000);
    CHECK(control.current() == 10000);
    for (int i = 0; i < 20; i++)
        control.second(0, 1);
    CHECK(control.current() == 10000);
}

TEST_CASE("the host's answer is what counts, and a smaller one lowers the ceiling") {
    BitrateControl control(10000, 3000);
    control.second(5, 1);
    REQUIRE(control.second(5, 1) == 8000);
    control.answered(8000, 8000);
    for (int i = 0; i < 50; i++)
        if (const int asked = control.second(0, 1))
            control.answered(asked, std::min(asked, 9200));
    CHECK(control.current() == 9200);
    for (int i = 0; i < 20; i++)
        CHECK(control.second(0, 1) == 0);
}
