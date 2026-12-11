#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <cstddef>
#include <iterator>
#include <string>

#include "look_palette.hpp"

using namespace look::palette;

// The before/after table in the PR comes from the same distance(), on the
// wall colours: before 72% mixed into the night, after accentOnDark.

TEST_CASE("dark rooms: every pair is told apart by its colour (distance over 40)") {
    const size_t n = std::size(kRooms);
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            const float d = distance(accentOnDark(kRooms[i].wall), accentOnDark(kRooms[j].wall));
            CHECK_MESSAGE(d > 40.0f, kRooms[i].id, " x ", kRooms[j].id, ": ", d);
        }
}

TEST_CASE("dark theme: the main text is 14:1 or more on the wall") {
    CHECK(contrast(kDarkInk, kDarkWall) >= 14.0f);
}

TEST_CASE("dark theme: every room's name is 3:1 or more on the wall") {
    for (const Room& room : kRooms)
        CHECK_MESSAGE(contrast(accentOnDark(room.wall), kDarkWall) >= kNameContrast, room.id);
}

TEST_CASE("dark theme: an inactive tab (ink at 55%) is 5:1 or more on the wall") {
    // home_view.cpp drawTabs: fade(ink, on ? 1 : 0.55).
    CHECK(contrast(over(kDarkInk, kDarkWall, 0.55f), kDarkWall) >= 5.0f);
}

TEST_CASE("a bright room keeps its own colour; a dark one is lifted, its hue kept") {
    const Rgb pc = accentOnDark(0xd63a22);
    CHECK(distance(pc, rgbOf(0xd63a22)) < 1.0f);
    const Rgb md = accentOnDark(0x24242c);
    CHECK(md.r > 0x24);
    CHECK(md.r == md.g);  // the hue is kept: red and green stay equal
}

TEST_CASE("an unknown room falls back to pc") {
    CHECK(std::string(roomOf("nope").id) == "pc");
    CHECK(std::string(roomOf("gba").id) == "gba");
}
