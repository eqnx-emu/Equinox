#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <string>
#include <vector>

#include "AudioCrossfade.hpp"
#include "AudioJitter.hpp"

namespace {

// Feeds packets on a clock the test controls. Packets arrive every 5 ms unless
// a test asks for a longer gap.
struct Feeder {
    AudioJitter& jitter;
    int64_t now = 0;

    AudioJitter::Decision feed(int queuedMs, int packetMs = 5, int pendingMs = 0,
                               bool slotFree = true, bool concealed = false,
                               int64_t gapMs = 5) {
        now += gapMs;
        return jitter.onPacket({pendingMs, queuedMs, slotFree, packetMs, concealed, now});
    }
};

// Feeds from an empty queue until playback starts, as the stream does at the start.
void prime(Feeder& f, int packetMs = 5) {
    for (int queued = 0; !f.feed(queued, packetMs).play; queued += packetMs) {
    }
}

} // namespace

TEST_CASE("the modes map to the three starts") {
    const auto legacy = AudioJitter::configFor(AudioMode::Legacy);
    CHECK(legacy.reserveMs == 0);
    CHECK_FALSE(legacy.fade);

    const auto fadeOnly = AudioJitter::configFor(AudioMode::FadeOnly);
    CHECK(fadeOnly.reserveMs == 0);
    CHECK(fadeOnly.fade);

    const auto reserve = AudioJitter::configFor(AudioMode::FadeReserve);
    CHECK(reserve.reserveMs == 10);
    CHECK(reserve.fade);
    CHECK(AudioJitter::RESERVE_MS == 10);
}

TEST_CASE("the 10 ms reserve waits for 10 ms before the start") {
    AudioJitter jitter;
    Feeder f{jitter};
    CHECK_FALSE(f.feed(0).play);
    CHECK(f.feed(5).play);
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("10 ms packets reach the reserve in one") {
    AudioJitter jitter;
    Feeder f{jitter};
    CHECK(f.feed(0, 10).play);
}

TEST_CASE("a steady 5 ms queue plays with no underrun and no fade") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    for (int i = 0; i < 20; i++) {
        const auto d = f.feed(5);
        CHECK(d.play);
        CHECK_FALSE(d.drop);
        CHECK_FALSE(d.fadeIn);
        CHECK_FALSE(d.crossfade);
    }
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("a packet 10 ms after the last one, with the queue at zero, is not silence") {
    // The last packet ends at 10 ms; this one arrives exactly at that end, so it is not a stall.
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(5);
    const auto late = f.feed(0, 5, 0, true, false, 10);
    CHECK(late.play);
    CHECK_FALSE(late.fadeIn);
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("a stall past the queue and one cycle drains the reserve: one underrun, a pause, and a fade on the restart") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(5);

    // The queue of 5 ms plus the packet at 15 ms play until 25 ms; the next one comes at 31 ms.
    const auto dry = f.feed(0, 5, 0, true, false, 16);
    CHECK_FALSE(dry.play);
    CHECK_FALSE(dry.drop);
    CHECK(dry.fadeIn);
    CHECK(jitter.stats().underruns == 1);

    const auto restart = f.feed(5);
    CHECK(restart.play);
    CHECK_FALSE(restart.fadeIn);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("a queue that stays dry while paused counts one underrun") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(0, 5, 0, true, false, 16);
    f.feed(0);
    f.feed(0);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("the start is not an underrun, even with an empty queue at the first packets") {
    AudioJitter jitter;
    Feeder f{jitter};
    f.feed(0);
    f.feed(0);
    f.feed(0);
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("a burst that fits the queue is kept whole") {
    AudioJitter jitter;
    Feeder f{jitter};
    for (int queued = 0; queued <= 35; queued += 5) {
        CHECK_FALSE(f.feed(queued).drop);
    }
    CHECK(jitter.stats().dropped == 0);
}

TEST_CASE("the queue ceiling drops only what would grow past 40 ms") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    CHECK_FALSE(f.feed(40).drop);
    CHECK(f.feed(45).drop);
    CHECK(f.feed(50).drop);
    CHECK(jitter.stats().dropped == 2);
}

TEST_CASE("a queue that stays above the ceiling drops every packet and keeps the voice playing") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    for (int i = 0; i < 100; i++) {
        const auto d = f.feed(41);
        CHECK(d.drop);
        CHECK(d.play);
    }
    CHECK(jitter.stats().dropped == 100);
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("moonlight's own backlog over 30 ms drops the packet") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    CHECK(f.feed(20, 5, 31).drop);
    CHECK_FALSE(f.feed(20).drop);
}

TEST_CASE("no free wave buffer drops the packet") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    CHECK(f.feed(20, 5, 0, false).drop);
}

TEST_CASE("the first drop of a run is saved, and the next kept packet crossfades from it") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);

    const auto first = f.feed(45);
    CHECK(first.drop);
    CHECK(first.saveStart);

    const auto second = f.feed(45);
    CHECK(second.drop);
    CHECK_FALSE(second.saveStart);

    const auto kept = f.feed(20);
    CHECK_FALSE(kept.drop);
    CHECK(kept.crossfade);
    CHECK_FALSE(kept.fadeIn);

    CHECK_FALSE(f.feed(20).crossfade);
}

TEST_CASE("a saved start is not crossfaded into audio that came after a dry queue") {
    // The drop keeps the 45 ms queue playing until 60 ms; the queue is dry by 66 ms.
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(45);
    const auto kept = f.feed(0, 5, 0, true, false, 51);
    CHECK_FALSE(kept.crossfade);
    CHECK(kept.fadeIn);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("a packet that arrives before the audio ends plus one cycle keeps the voice playing") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    const auto d = f.feed(0);
    CHECK(d.play);
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("fade only with perfect arrivals never fades in") {
    AudioJitter jitter(AudioJitter::configFor(AudioMode::FadeOnly));
    Feeder f{jitter};
    for (int i = 0; i < 10; i++) {
        const auto d = f.feed(0);
        CHECK(d.play);
        CHECK_FALSE(d.fadeIn);
    }
    CHECK(jitter.stats().underruns == 0);
}

TEST_CASE("legacy plays from the first packet, never pauses, and has no fade") {
    AudioJitter jitter(AudioJitter::configFor(AudioMode::Legacy));
    Feeder f{jitter};
    const auto first = f.feed(0);
    CHECK(first.play);
    CHECK_FALSE(first.fadeIn);

    const auto dry = f.feed(0, 5, 0, true, false, 16);
    CHECK(dry.play);
    CHECK_FALSE(dry.fadeIn);
    CHECK(jitter.stats().underruns == 1);

    const auto drop = f.feed(45);
    CHECK(drop.drop);
    CHECK_FALSE(drop.saveStart);

    const auto kept = f.feed(20);
    CHECK_FALSE(kept.crossfade);
    CHECK_FALSE(kept.fadeIn);
}

TEST_CASE("legacy counts every silence, one per late packet") {
    AudioJitter jitter(AudioJitter::configFor(AudioMode::Legacy));
    Feeder f{jitter};
    f.feed(0);
    for (int i = 0; i < 5; i++)
        f.feed(0, 5, 0, true, false, 15);
    CHECK(jitter.stats().underruns == 5);
}

TEST_CASE("fade only starts at once, and the restart after a dry queue fades in") {
    AudioJitter jitter(AudioJitter::configFor(AudioMode::FadeOnly));
    Feeder f{jitter};
    CHECK(f.feed(0).play);
    const auto restart = f.feed(0, 5, 0, true, false, 16);
    CHECK(restart.play);
    CHECK(restart.fadeIn);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("the counters track arrivals, lost packets and the queue level after the start") {
    AudioJitter jitter;
    Feeder f{jitter};
    f.feed(0, 5, 0, true, true);
    f.feed(10);
    CHECK(jitter.stats().packets == 2);
    CHECK(jitter.stats().concealed == 1);
    // The second packet starts playback, so its queue level is not counted yet.
    CHECK(jitter.stats().queuedCount == 0);
    CHECK(jitter.stats().minQueuedMs == -1);

    f.feed(10);
    const auto& s = jitter.stats();
    CHECK(s.queuedCount == 1);
    CHECK(s.minQueuedMs == 10);
    CHECK(s.queuedSumMs == 10);
    CHECK(s.underruns == 0);
}

TEST_CASE("reset clears the counters and the reserve") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(0, 5, 0, true, false, 16);
    jitter.reset();
    CHECK(jitter.stats().packets == 0);
    CHECK(jitter.stats().underruns == 0);
    CHECK_FALSE(f.feed(0).play);
}

TEST_CASE("the fade-in ramps the first frames from silence, mono") {
    std::vector<int16_t> samples(10, 1000);
    applyFadeIn(samples.data(), samples.size(), 1, 4);
    CHECK(samples[0] == 0);
    CHECK(samples[1] == 250);
    CHECK(samples[2] == 500);
    CHECK(samples[3] == 750);
    CHECK(samples[4] == 1000);
    CHECK(samples[9] == 1000);
}

TEST_CASE("the fade-in keeps both channels of a frame together") {
    std::vector<int16_t> samples(8, 1000);
    applyFadeIn(samples.data(), 4, 2, 4);
    CHECK(samples[0] == 0);
    CHECK(samples[1] == 0);
    CHECK(samples[2] == 250);
    CHECK(samples[3] == 250);
    CHECK(samples[6] == 750);
    CHECK(samples[7] == 750);
}

TEST_CASE("the crossfade blends each channel from the dropped start, rounded") {
    // Stereo, 3 frames: weights 1/4, 2/4, 3/4 from `from` to `to`.
    const int16_t from[] = {0, 1000, 0, 1000, 0, 1000};
    int16_t to[] = {400, -1000, 400, -1000, 400, -1000, 7, 7};
    crossfadeAudio(from, to, 3, 2);
    const int16_t expected[] = {100, 500, 200, 0, 300, -500, 7, 7};
    for (int i = 0; i < 8; i++)
        CHECK(to[i] == expected[i]);
}

TEST_CASE("equal audio passes the crossfade unchanged, and the extremes do not wrap") {
    std::vector<int16_t> from(144), to(144);
    for (int i = 0; i < 144; i++)
        from[i] = to[i] = i % 2 ? 32767 : -32768;
    crossfadeAudio(from.data(), to.data(), 72, 2);
    bool same = true;
    for (int i = 0; i < 144; i++)
        same = same && to[i] == from[i];
    CHECK(same);
}

TEST_CASE("the stream line gets the mode and the audio counters, or nothing without audio") {
    AudioJitterStats none;
    CHECK(formatAudioJitter(none).empty());

    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(0, 5, 0, true, false, 16);
    const std::string line = formatAudioJitter(jitter.stats());
    CHECK(line.find("mode=fade-reserve") != std::string::npos);
    CHECK(line.find("underruns=1") != std::string::npos);
    CHECK(line.find("queue_min=0ms") != std::string::npos);
}

TEST_CASE("a burst of six packets ends at 20 ms, so a packet at 30 ms is an underrun") {
    // libnx takes at most 4 buffers (20 ms) per update, so the last 5 ms of the burst is not played yet.
    AudioJitter jitter(AudioJitter::configFor(AudioMode::FadeOnly));
    Feeder f{jitter};
    for (int queued = 0; queued <= 25; queued += 5)
        f.feed(queued, 5, 0, true, false, 0);
    CHECK(jitter.stats().underruns == 0);

    const auto late = f.feed(0, 5, 0, true, false, 30);
    CHECK(late.play);
    CHECK(late.fadeIn);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("a packet after a burst with buffers still queued gets no fade on top of them") {
    AudioJitter jitter(AudioJitter::configFor(AudioMode::FadeOnly));
    Feeder f{jitter};
    for (int queued = 0; queued <= 25; queued += 5)
        f.feed(queued, 5, 0, true, false, 0);

    const auto late = f.feed(10, 5, 0, true, false, 40);
    CHECK(late.play);
    CHECK_FALSE(late.fadeIn);
    CHECK(jitter.stats().underruns == 1);
}

TEST_CASE("a packet 5 ms after the audio end is within the tolerance, 6 ms after is not") {
    AudioJitter jitter;
    Feeder f{jitter};
    prime(f);
    f.feed(5);

    const auto onTime = f.feed(0, 5, 0, true, false, 15);
    CHECK(onTime.play);
    CHECK(jitter.stats().underruns == 0);

    AudioJitter late;
    Feeder g{late};
    prime(g);
    g.feed(5);
    g.feed(0, 5, 0, true, false, 16);
    CHECK(late.stats().underruns == 1);
}