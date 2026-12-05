#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <algorithm>
#include <functional>

#include "DecoderClock.hpp"

// A decoder with the clocks of the Switch. Work is in millions of cycles per
// frame: a light 1080p stream takes about 1.6, and at 120 FPS the highest clock
// keeps up with 5.9.
struct Decoder {
    static constexpr int kFps = 120;
    DecoderClock rule{kFps};
    uint32_t clock = 716800000;
    double free = 0, worstMs = 0;
    int frame = 0, changes = 0, raisedAfter = -1;

    void set(uint32_t wanted) {
        const uint32_t steps[] = {268800000, 384000000, 448000000, 486400000, 550400000, 576000000,
                                  614400000, 652800000, 678400000, 691200000, 716800000};
        const uint32_t* step = std::lower_bound(std::begin(steps), std::end(steps), wanted);
        clock = step == std::end(steps) ? 716800000 : *step;
        changes++;
    }

    void run(double seconds, const std::function<double(int)>& work) {
        worstMs = 0;
        changes = 0;
        raisedAfter = -1;
        for (int i = 0; i < seconds * kFps; i++, frame++) {
            const double arrived = (double)frame / kFps;
            const double took = work(i) * 1e6 / clock;
            free = std::max(arrived, free) + took;
            worstMs = std::max(worstMs, (free - arrived) * 1e3);
            if (const uint32_t wanted = rule.decoded(clock, (uint64_t)(took * 1e6))) {
                set(wanted);
                if (clock == 716800000 && raisedAfter < 0)
                    raisedAfter = i + 1;
            }
        }
    }
    void run(double seconds, double work) {
        run(seconds, [work](int) { return work; });
    }
};

TEST_CASE("a light stream lowers the clock once and stays there") {
    Decoder d;
    d.run(4, 1.6);
    CHECK(d.clock == 716800000);
    d.run(60, 1.6);
    CHECK(d.clock == 384000000);
    CHECK(d.changes == 1);
    CHECK(d.worstMs < 5);
}

TEST_CASE("a burst goes to the highest clock within a few frames") {
    Decoder d;
    d.run(10, 1.6);
    d.run(0.5, 5);
    CHECK(d.clock == 716800000);
    CHECK(d.raisedAfter <= 4);
    CHECK(d.worstMs < 25);
    d.run(4, 1.6);
    CHECK(d.clock == 716800000);
    d.run(10, 1.6);
    CHECK(d.clock == 384000000);
}

TEST_CASE("a heavy stream stays at the highest clock") {
    Decoder d;
    d.run(10, 1.6);
    d.run(30, 5.2);
    CHECK(d.clock == 716800000);
    CHECK(d.changes == 1);
    d.run(20, 1.6);
    CHECK(d.clock == 384000000);
}

TEST_CASE("bursts that keep coming do not make it go up and down") {
    Decoder d;
    d.run(10, 1.6);
    const auto bursts = [](int i) { return i % (2 * Decoder::kFps) < 12 ? 5 : 1.6; };
    d.run(60, bursts);
    CHECK(d.clock == 716800000);
    CHECK(d.changes == 1);
}

TEST_CASE("one late frame is not a slow decoder") {
    Decoder d;
    d.run(10, 1.6);
    d.run(1, [](int i) { return i == 60 ? 3.2 : 1.6; });
    CHECK(d.changes == 0);
}

TEST_CASE("pinned, a light stream keeps the highest clock") {
    Decoder d;
    d.rule = DecoderClock(Decoder::kFps, true);
    d.run(60, 1.6);
    CHECK(d.clock == 716800000);
    CHECK(d.changes == 0);
}

TEST_CASE("pinned, a lower clock goes back to the top at once") {
    Decoder d;
    d.rule = DecoderClock(Decoder::kFps, true);
    d.rule.decoded(716800000, 1000);
    d.clock = 384000000;
    d.run(1.0 / Decoder::kFps, 1.6);
    CHECK(d.clock == 716800000);
}

TEST_CASE("pinned, a clock the driver keeps below the top is asked for once") {
    DecoderClock rule(60, true);
    rule.decoded(716800000, 1000);
    CHECK(rule.decoded(614400000, 1000) == DecoderClock::kHighest);
    CHECK(rule.decoded(614400000, 1000) == 0);
    CHECK(rule.decoded(614400000, 1000) == 0);
    CHECK(rule.decoded(576000000, 1000) == DecoderClock::kHighest);
    rule.decoded(716800000, 1000);
    CHECK(rule.decoded(576000000, 1000) == DecoderClock::kHighest);
}

TEST_CASE("tells the average clock and the time at the top") {
    DecoderClock rule(60);
    CHECK(rule.averageMhz() == 0);
    CHECK(rule.topPercent() == 0);
    rule.decoded(700000000, 1000);
    rule.decoded(300000000, 1000);
    CHECK(rule.averageMhz() == doctest::Approx(500));
    CHECK(rule.topPercent() == doctest::Approx(50));
}
