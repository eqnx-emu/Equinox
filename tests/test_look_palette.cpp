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
    // look.cpp colorsOf: inactive = kDarkInactiveTab; home_view.cpp drawTabs uses it.
    CHECK(kDarkInactiveTab == 0.55f);
    CHECK(contrast(over(kDarkInk, kDarkWall, kDarkInactiveTab), kDarkWall) >= 5.0f);
}

TEST_CASE("light theme: an inactive tab is 3:1 or more on its own wall, in every room") {
    // Large text (the tab is 25px): 3:1 is the floor.
    for (const Room& room : kRooms) {
        const Rgb wall = rgbOf(room.wall);
        CHECK_MESSAGE(contrast(over(rgbOf(room.ink), wall, kLightInactiveTab), wall) >= 3.0f, room.id);
    }
}

TEST_CASE("light theme: most inactive tabs reach 4.5:1 (13 of 17)") {
    int reached = 0;
    for (const Room& room : kRooms) {
        const Rgb wall = rgbOf(room.wall);
        if (contrast(over(rgbOf(room.ink), wall, kLightInactiveTab), wall) >= 4.5f)
            reached++;
    }
    CHECK(reached >= 13);
}

TEST_CASE("light theme: an inactive tab stays visibly dimmer than the active one") {
    // The active tab is full ink; the gap must still be at least 1:1 of contrast.
    CHECK(kLightInactiveTab < 1.0f);
    for (const Room& room : kRooms) {
        const Rgb wall = rgbOf(room.wall);
        const Rgb ink = rgbOf(room.ink);
        CHECK_MESSAGE(contrast(ink, wall) - contrast(over(ink, wall, kLightInactiveTab), wall) >= 1.0f,
                      room.id);
    }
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
