#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "StreamLog.hpp"

namespace fs = std::filesystem;

static std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

static std::string freshPath(const char* name) {
    const fs::path path = fs::temp_directory_path() / name;
    fs::remove(path);
    return path.string();
}

TEST_CASE("the summary is one line with every field") {
    StreamSummary s;
    s.date = "2026-12-02 19:20:11";
    s.version = "1.12.1";
    s.handheld = true;
    s.width = 1280;
    s.height = 720;
    s.fps = 60;
    s.codec = "HEVC";
    s.seconds = 125;
    s.asked_kbps = 20000;
    s.average_kbps = 18250;
    s.peak_kbps = 25100;
    s.received_frames = 7490;
    s.lost_frames = 10;
    s.idr_requests = 3;
    s.rfi_requests = 2;
    s.rfi_recoveries = 1;
    s.decoder_overflows = 1;
    s.dropped_frames = 40;
    s.decode_ms = 1.25f;
    s.host_ms = 5.25f;
    s.host_max_ms = 11.5f;
    s.poll_ms = 4.25f;
    s.decoder_mhz = 448;
    s.decoder_top_percent = 12;
    s.rtt_ms = 4;
    s.rtt_max_ms = 31;
    s.upscaling = true;
    s.receive_buffer = 1048576;
    s.end = "stopped";
    CHECK(formatStreamSummary(s) ==
          "2026-12-02 19:20:11 v1.12.1 handheld 1280x720@60 HEVC time=125s "
          "asked=20.0Mbps got=18.2Mbps peak=25.1Mbps frames=7490 lost=10(0.13%) "
          "idr=3 rfi=2 rfi_recovered=1 decoder_overflow=1 dropped=40 decode=1.25ms nvdec=448MHz nvdec_top=12% rtt=4ms rtt_max=31ms "
          "upscaling=on rcvbuf=1048576 host=5.25ms host_max=11.5ms poll=4.25ms end=stopped\n");
}

TEST_CASE("a stream without frames or a known buffer still makes a sane line") {
    const std::string line = formatStreamSummary(StreamSummary{});
    CHECK(line.find("lost=0(0.00%)") != std::string::npos);
    CHECK(line.find("rcvbuf=?") != std::string::npos);
    CHECK(line.find(" docked ") != std::string::npos);
    CHECK(line.find("nan") == std::string::npos);
}

TEST_CASE("the command-to-screen summary goes before the line break when there is one") {
    StreamSummary s;
    s.end = "stopped";
    const std::string plain = formatStreamSummary(s);
    s.input_latency = "cmd_to_screen_floor(mean/median/p95 ms, n=3): total=30.0/29.0/35.0";
    const std::string line = formatStreamSummary(s);
    CHECK(line == plain.substr(0, plain.size() - 1) + " " + s.input_latency + "\n");
}

TEST_CASE("events are counted from the library's own messages") {
    StreamEvents e;
    e.note("IDR frame request sent");
    e.note("IDR frame request sent");
    e.note("Requesting IDR frame on behalf of DR");  // the request itself follows
    e.note("Invalidate reference frame request sent (10 to 12)");
    e.note("Next post-invalidation frame is: 13 (P-frame)");
    e.note("Next post-invalidation frame is: 40 (I-frame)");  // the host sent a keyframe anyway
    e.note("Video decode unit queue overflow");
    e.note("Selected receive buffer size: 2000000");
    e.note("Actual receive buffer size: 1048576");
    CHECK(e.idr_requests == 2);
    CHECK(e.rfi_requests == 1);
    CHECK(e.rfi_recoveries == 1);
    CHECK(e.decoder_overflows == 1);
    CHECK(e.receive_buffer == 1048576);
    e.reset();
    CHECK(e.idr_requests == 0);
    CHECK(e.receive_buffer == 0);
}

TEST_CASE("the log is appended to") {
    const std::string path = freshPath("eqx_stream_append.log");
    CHECK(appendCapped(path, "one\n", 100));
    CHECK(appendCapped(path, "two\n", 100));
    CHECK(slurp(path) == "one\ntwo\n");
}

TEST_CASE("a full log drops its oldest lines, whole, and keeps the new one") {
    const std::string path = freshPath("eqx_stream_cap.log");
    for (int i = 10; i < 60; i++)
        REQUIRE(appendCapped(path, "line " + std::to_string(i) + "\n", 100));
    const std::string text = slurp(path);
    CHECK(text.size() <= 100);
    CHECK(text.rfind("line ", 0) == 0);
    CHECK(text.size() % 8 == 0);
    CHECK(text.substr(text.size() - 8) == "line 59\n");
}

TEST_CASE("a log that cannot be opened is reported") {
    CHECK_FALSE(appendCapped((fs::temp_directory_path() / "no_such_dir" / "x.log").string(), "a\n", 100));
}

TEST_CASE("the audio counters follow the latency on the line, and a stream without audio has none") {
    StreamSummary bare;
    CHECK(formatStreamSummary(bare).find("audio ") == std::string::npos);

    StreamSummary s;
    s.input_latency = "cmd_to_screen_floor(mean/median/p95 ms, n=3): total=30.0/29.0/35.0";
    s.audio = "audio underruns=1 dropped=0 concealed=0 queue_min=0ms queue_avg=12.5ms";
    const std::string line = formatStreamSummary(s);
    CHECK(line.ends_with(" " + s.input_latency + " " + s.audio + "\n"));

    StreamSummary audioOnly;
    audioOnly.audio = s.audio;
    CHECK(formatStreamSummary(audioOnly).ends_with(" " + s.audio + "\n"));
}

TEST_CASE("the capacity audio line gives the window, then the whole stream marked as such") {
    CapacityAudioLine line;
    line.date = "2026-12-16 13:00:00";
    line.stage = 2;
    line.stages = 4;
    line.bitrateKbps = 8000;
    line.packets = 1600;
    line.underruns = 3;
    line.dropped = 37;
    line.emptyArrivals = 3;
    line.expected = 1600;
    line.concealed = 4;
    line.sound = "failed";
    line.sessionTotal = "audio mode=fade-only underruns=5 dropped=40 concealed=0 queue_min=0ms "
                        "queue_avg=30.0ms gap_max=24ms gap_over20=2";
    CHECK(formatCapacityAudio(line) ==
          "2026-12-16 13:00:00 stage=2/4 bitrate=8000kbps window: packets=1600 expected=1600 "
          "underruns=3 dropped=37 empty_arrivals=3 concealed=4 cut_pct=2.50 sound=failed "
          "session_total: " + line.sessionTotal + "\n");

    CapacityAudioLine none;
    none.date = line.date;
    none.stage = 1;
    none.stages = 4;
    none.bitrateKbps = 2000;
    none.sound = "none";
    CHECK(formatCapacityAudio(none) ==
          "2026-12-16 13:00:00 stage=1/4 bitrate=2000kbps window: packets=0 expected=0 "
          "underruns=0 dropped=0 empty_arrivals=0 concealed=0 cut_pct=0.00 sound=none "
          "session_total: audio=none\n");
}
