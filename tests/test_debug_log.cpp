#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "DebugLog.hpp"

TEST_CASE("a sample line leaves out what is not known") {
    JsonLine video;
    video.whole("w", 1280).whole("h", 720).text("codec", "HEVC");
    const std::string line = JsonLine(1764950400123, "s")
                                 .num("rx_fps", 59.94, 2)
                                 .num("host_ms", std::nullopt)
                                 .num("loss_pct", NAN)
                                 .whole("net_lost", 3)
                                 .flag("poor", false)
                                 .flag("docked", std::nullopt)
                                 .list("cpu", {12.4, 80.6, NAN})
                                 .object("video", video.bare())
                                 .line();
    CHECK(line ==
          "{\"t\":1764950400123,\"k\":\"s\",\"rx_fps\":59.94,\"net_lost\":3,\"poor\":false,"
          "\"cpu\":[12,81,null],\"video\":{\"w\":1280,\"h\":720,\"codec\":\"HEVC\"}}\n");
}

TEST_CASE("text is escaped") {
    const std::string line = JsonLine(1, "e").text("msg", "a \"b\" \\ c\nd").line();
    CHECK(line == "{\"t\":1,\"k\":\"e\",\"msg\":\"a \\\"b\\\" \\\\ c\\u000ad\"}\n");
}

TEST_CASE("session ids sort by time and carry four hex digits") {
    const std::string id = debugSessionId(0, 0xbeef);
    CHECK(id.size() == 20);
    CHECK(id[8] == '-');
    CHECK(id[15] == '-');
    CHECK(id.substr(16) == "beef");
}

TEST_CASE("counters that restart with a new connection still give a delta") {
    CHECK(grewBy(130, 100) == 30);
    CHECK(grewBy(7, 100) == 7);
}

TEST_CASE("a core's busy percent comes from its idle ticks") {
    CHECK(*busyPercent(750, 0, 1000, 0) == doctest::Approx(25.0));
    CHECK(*busyPercent(2000, 1000, 2000, 1000) == doctest::Approx(0.0));
    CHECK(*busyPercent(1000, 1000, 2000, 1000) == doctest::Approx(100.0));
    CHECK_FALSE(busyPercent(10, 0, 5, 5).has_value());
    CHECK_FALSE(busyPercent(0, 10, 20, 5).has_value());
}

TEST_CASE("the card keeps the newest files within the cap") {
    const std::vector<DebugFile> files{{"20261205-120000-aaaa.jsonl", 40},
                                       {"runner-20261204-090000-snes9x.jsonl", 30},
                                       {"20261203-080000-bbbb.jsonl", 50},
                                       {"20261206-100000-cccc.jsonl", 20}};
    CHECK(debugFilesOverCap(files, 1000, "").empty());
    const auto removed = debugFilesOverCap(files, 70, "");
    REQUIRE(removed.size() == 2);
    CHECK(removed[0] == "20261203-080000-bbbb.jsonl");
    CHECK(removed[1] == "runner-20261204-090000-snes9x.jsonl");
    // The file being written stays even when it is the oldest.
    const auto kept = debugFilesOverCap(files, 70, "20261203-080000-bbbb.jsonl");
    CHECK(std::find(kept.begin(), kept.end(), "20261203-080000-bbbb.jsonl") == kept.end());
}

TEST_CASE("a card file is sent under its own name") {
    CHECK(debugFileSession("20261205-120000-aaaa.jsonl") == "20261205-120000-aaaa");
    CHECK(debugFileSession("runner-20261204-090000-pcsx-rearmed.jsonl") ==
          "runner-20261204-090000-pcsx-rearmed");
}

TEST_CASE("requests end at a line within the size") {
    const std::string data = "aaaa\nbbbb\ncccc\n";
    CHECK(debugBatchEnd(data, 0, 100) == data.size());
    CHECK(debugBatchEnd(data, 0, 11) == 10);
    CHECK(debugBatchEnd(data, 10, 11) == data.size());
    CHECK(debugBatchEnd(data, 0, 3) == 5);  // one line longer than the size goes alone
    CHECK(debugBatchEnd(data, data.size(), 10) == data.size());
    CHECK(debugBatchEnd("aaaa\nbb", 0, 100) == 5);  // a line still being written waits
}
