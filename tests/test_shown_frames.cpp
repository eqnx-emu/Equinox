#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "ShownFrames.hpp"

using namespace std::chrono_literals;

static const auto start = ShownFrames::Clock::time_point{} + 1h;

TEST_CASE("redraws of the same frame are not counted") {
    ShownFrames frames;
    for (int i = 0; i < 12; i++)
        frames.drawn(i % 2 == 0, start + i * 7ms);
    CHECK(frames.count == 6);
}

TEST_CASE("the longest wait between new frames, then cleared") {
    ShownFrames frames;
    frames.drawn(true, start);
    frames.drawn(false, start + 16ms);
    frames.drawn(true, start + 33ms);
    frames.drawn(false, start + 50ms);
    frames.drawn(false, start + 66ms);
    frames.drawn(true, start + 100ms);
    CHECK(frames.takeLongestGap(start + 100ms) == 67ms);
    frames.drawn(true, start + 117ms);
    CHECK(frames.takeLongestGap(start + 117ms) == 17ms);
}

TEST_CASE("a freeze still going on counts") {
    ShownFrames frames;
    frames.drawn(true, start);
    for (int i = 1; i <= 30; i++)
        frames.drawn(false, start + i * 16ms);
    CHECK(frames.takeLongestGap(start + 480ms) == 480ms);
}

TEST_CASE("time the screen wasn't drawn is not a wait") {
    ShownFrames frames;
    frames.drawn(true, start);
    CHECK(frames.takeLongestGap(start + 30s) == 0ms);
    frames.drawn(false, start + 30s);
    frames.drawn(true, start + 30s + 16ms);
    CHECK(frames.takeLongestGap(start + 30s + 16ms) == 0ms);
    frames.drawn(true, start + 30s + 33ms);
    CHECK(frames.takeLongestGap(start + 30s + 33ms) == 17ms);
}

TEST_CASE("the wait for a stream's first frame is not a gap") {
    ShownFrames frames;
    for (int i = 0; i <= 380; i++)
        frames.drawn(false, start + i * 16ms);
    CHECK(frames.takeLongestGap(start + 380 * 16ms) == 0ms);
    frames.drawn(true, start + 381 * 16ms);
    CHECK(frames.takeLongestGap(start + 381 * 16ms) == 0ms);
    frames.drawn(true, start + 383 * 16ms);
    CHECK(frames.takeLongestGap(start + 383 * 16ms) == 32ms);
}
