#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "FrameWaits.hpp"

using namespace std::chrono_literals;

TEST_CASE("no frame shown, no figure") {
    FrameWaits waits;
    CHECK_FALSE(waits.take().has_value());
}

TEST_CASE("average and 95th percentile, then cleared") {
    FrameWaits waits;
    for (int i = 1; i <= 100; i++)
        waits.add(std::chrono::milliseconds(i));
    const auto s = waits.take();
    REQUIRE(s.has_value());
    CHECK(s->avg == doctest::Approx(50.5));
    CHECK(s->p95 == doctest::Approx(95));
    CHECK_FALSE(waits.take().has_value());
}

TEST_CASE("one held frame shows in the percentile, not much in the average") {
    FrameWaits waits;
    for (int i = 0; i < 59; i++)
        waits.add(8ms);
    waits.add(25ms);
    const auto s = waits.take();
    REQUIRE(s.has_value());
    CHECK(s->avg == doctest::Approx(8.283).epsilon(0.01));
    CHECK(s->p95 == doctest::Approx(8));
}

TEST_CASE("never read, it stays small") {
    FrameWaits waits;
    for (int i = 0; i < 10000; i++)
        waits.add(std::chrono::milliseconds(i < 9990 ? 100 : 1));
    const auto s = waits.take();
    REQUIRE(s.has_value());
    CHECK(s->avg < 100);
}
