#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "RowCursor.hpp"

#include <vector>

// Rows: 0 title, 1 row, 2 row, 3 title, 4 row, 5 title (the last one).
namespace {
const std::vector<bool> kTitles = {true, false, false, true, false, true};
const auto isTitle = [](std::size_t i) { return kTitles[i]; };
} // namespace

TEST_CASE("a step from a row goes to the next row, over a title") {
    CHECK(list_cursor::nearestRow(6, 3, 1, isTitle) == 4);  // 3 is a title: onto 4
    CHECK(list_cursor::nearestRow(6, 2, 1, isTitle) == 2);  // already a row: stays
}

TEST_CASE("a step back goes over titles too") {
    CHECK(list_cursor::nearestRow(6, 3, -1, isTitle) == 2);  // 3 is a title: onto 2
    CHECK(list_cursor::nearestRow(6, 1, -1, isTitle) == 1);
}

TEST_CASE("when only titles are left that way, the cursor looks back") {
    // From 4 down, only the title at 5 is left: the row at 4 stays.
    CHECK(list_cursor::nearestRow(6, 5, 1, isTitle) == 4);
    // From the first title up, nothing is above it: the first row below.
    CHECK(list_cursor::nearestRow(6, 0, -1, isTitle) == 1);
}

TEST_CASE("a cursor set on a title moves to the nearest row") {
    CHECK(list_cursor::nearestRow(6, 0, 1, isTitle) == 1);
    CHECK(list_cursor::nearestRow(6, 3, -1, isTitle) == 2);
}

TEST_CASE("an index past the end is clamped, and the empty and all-title lists are safe") {
    CHECK(list_cursor::nearestRow(6, 99, -1, isTitle) == 4);
    CHECK(list_cursor::nearestRow(0, 0, 1, isTitle) == 0);
    const auto allTitles = [](std::size_t) { return true; };
    CHECK(list_cursor::nearestRow(2, 0, 1, allTitles) == 0);
    CHECK(list_cursor::nearestRow(6, 3, 1, nullptr) == 3);  // no titles: index as it is
}
