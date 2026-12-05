#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>

// Picks the stream's bitrate from what the network did each second: 20% less
// after two bad seconds in a row (more than 2% loss, or the round trip 30 ms
// above the best one of the last minute), 5% more after ten good ones. After a
// cut for the round trip, it only counts as bad again 30 ms above the lowest one
// held for three seconds since the cut, so a route that stays slower, or slowly
// gets faster again, costs one cut. Never above the bitrate the
// user chose, never below the least recommended for the video.
class BitrateControl {
  public:
    BitrateControl(int ceilingKbps, int floorKbps)
        : ceiling(ceilingKbps), floor(std::min(floorKbps, ceilingKbps)), kbps(ceilingKbps) {}

    // One second of the stream. The new bitrate when it changes, else 0.
    int second(double lossPct, uint32_t rttMs) {
        recentRtt.push_back(rttMs);
        if (recentRtt.size() > 60)
            recentRtt.pop_front();
        if (cutRtt) {
            const auto last3 = recentRtt.end() - std::min<std::ptrdiff_t>(3, recentRtt.size());
            cutRtt = std::min(cutRtt, *std::max_element(last3, recentRtt.end()));
        }
        const uint32_t bestRtt = *std::min_element(recentRtt.begin(), recentRtt.end());
        const bool slow = rttMs > std::max(bestRtt, cutRtt) + 30;
        const bool bad = lossPct > 2.0 || slow;
        badSeconds = bad ? badSeconds + 1 : 0;
        goodSeconds = bad ? 0 : goodSeconds + 1;
        int next = kbps;
        if (badSeconds >= 2) {
            next = std::max(floor, kbps * 4 / 5);
            badSeconds = 0;
            if (slow)
                cutRtt = rttMs;
        } else if (goodSeconds >= 10) {
            next = std::min(ceiling, kbps + std::max(1, kbps / 20));
            goodSeconds = 0;
        }
        if (next == kbps)
            return 0;
        kbps = next;
        return kbps;
    }

    // The host applied `applied` when asked for `asked`: it is what counts. A
    // host that gives less than asked has a lower ceiling than the user's.
    void answered(int asked, int applied) {
        kbps = applied;
        if (applied < asked)
            ceiling = std::max(floor, applied);
    }

    [[nodiscard]] int current() const { return kbps; }

  private:
    int ceiling;
    const int floor;
    int kbps;
    std::deque<uint32_t> recentRtt;
    uint32_t cutRtt = 0;
    int badSeconds = 0, goodSeconds = 0;
};
