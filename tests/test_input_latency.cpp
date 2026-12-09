#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "InputLatency.hpp"

// Frame 10 carries the command; times in us on the client clock.
static void stampFrame(InputLatency& l, uint32_t frame, uint64_t received) {
    l.received(frame, received);
    l.decoded(frame, received + 3000);
}

TEST_CASE("a report and a shown frame make one sample whose stages add up") {
    InputLatency l;
    stampFrame(l, 10, 20000);
    l.picked(10, 30000);
    l.refreshed(33000);
    CHECK(l.take().empty());  // no report yet

    // sent at 1000, host waited 4 ms and sent in 2 ms
    l.report(10, 1000, 4000, 2000);
    const auto samples = l.take();
    REQUIRE(samples.size() == 1);
    const auto& s = samples[0];
    CHECK(s.total == doctest::Approx(32.0));
    CHECK(s.host_wait == doctest::Approx(4.0));
    CHECK(s.host_send == doctest::Approx(2.0));
    CHECK(s.network == doctest::Approx(13.0));
    CHECK(s.decode == doctest::Approx(3.0));
    CHECK(s.queue == doctest::Approx(7.0));
    CHECK(s.display == doctest::Approx(3.0));
    CHECK(s.slack() == doctest::Approx(10.0));
    CHECK(s.host_wait + s.host_send + s.network + s.decode + s.queue + s.display ==
          doctest::Approx(s.total));
    CHECK(l.take().empty());
}

TEST_CASE("a report before the frame is shown waits for the refresh") {
    InputLatency l;
    l.report(10, 1000, 4000, 2000);
    stampFrame(l, 10, 20000);
    l.picked(10, 30000);
    CHECK(l.take().empty());
    l.refreshed(33000);
    CHECK(l.take().size() == 1);
}

TEST_CASE("a dropped frame is measured until the next frame shown") {
    InputLatency l;
    stampFrame(l, 10, 20000);  // never picked
    stampFrame(l, 11, 25000);
    l.picked(11, 30000);
    l.refreshed(33000);
    l.report(10, 1000, 4000, 2000);
    const auto samples = l.take();
    REQUIRE(samples.size() == 1);
    CHECK(samples[0].total == doctest::Approx(32.0));
    CHECK(samples[0].queue == doctest::Approx(7.0));  // decoded 10 at 23 ms, picked 11 at 30 ms
}

TEST_CASE("a frame shown again only counts its first refresh") {
    InputLatency l;
    stampFrame(l, 10, 20000);
    l.picked(10, 30000);
    l.refreshed(33000);
    l.picked(10, 46000);
    l.refreshed(50000);
    l.report(10, 1000, 0, 0);
    const auto samples = l.take();
    REQUIRE(samples.size() == 1);
    CHECK(samples[0].total == doctest::Approx(32.0));
}

TEST_CASE("reports for frames that left the history are dropped") {
    InputLatency l;
    l.report(10, 1000, 0, 0);
    stampFrame(l, 10 + 256, 20000);  // overwrites frame 10's slot
    l.picked(10 + 256, 30000);
    l.refreshed(33000);
    CHECK(l.take().empty());
    l.reset();
    stampFrame(l, 10, 20000);
    l.picked(10, 30000);
    l.refreshed(33000);
    CHECK(l.take().empty());  // the old report went with the reset
}

TEST_CASE("summary gives mean, median and p95 per stage") {
    std::vector<InputLatency::Sample> samples;
    for (int i = 1; i <= 20; i++) {
        InputLatency::Sample s;
        s.total = (float)i;
        samples.push_back(s);
    }
    const auto sum = InputLatency::summarize(samples);
    CHECK(sum.count == 20);
    CHECK(sum.total.mean == doctest::Approx(10.5));
    CHECK(sum.total.median == doctest::Approx(11.0));
    CHECK(sum.total.p95 == doctest::Approx(20.0));
    CHECK(InputLatency::summarize({}).count == 0);
    CHECK(formatInputLatency(sum).find("total=10.5/11.0/20.0") != std::string::npos);
}
