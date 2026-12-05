#pragma once

#include <algorithm>
#include <cstdint>

// Picks the stream's bitrate from what the network did each second: 20% less
// after two bad seconds in a row (more than 2% loss, or the round trip 30 ms
// above the best one of the stream), 5% more after ten good ones. Never above
// the bitrate the user chose, never below the least recommended for the video.
class BitrateControl {
  public:
    BitrateControl(int ceilingKbps, int floorKbps)
        : ceiling(ceilingKbps), floor(std::min(floorKbps, ceilingKbps)), kbps(ceilingKbps) {}

    // One second of the stream. The new bitrate when it changes, else 0.
    int second(double lossPct, uint32_t rttMs) {
        bestRtt = std::min(bestRtt, rttMs);
        const bool bad = lossPct > 2.0 || rttMs > bestRtt + 30;
        badSeconds = bad ? badSeconds + 1 : 0;
        goodSeconds = bad ? 0 : goodSeconds + 1;
        int next = kbps;
        if (badSeconds >= 2) {
            next = std::max(floor, kbps * 4 / 5);
            badSeconds = 0;
        } else if (goodSeconds >= 10) {
            next = std::min(ceiling, kbps + std::max(1, kbps / 20));
            goodSeconds = 0;
        }
        if (next == kbps)
            return 0;
        kbps = next;
        return kbps;
    }

    [[nodiscard]] int current() const { return kbps; }

  private:
    const int ceiling, floor;
    int kbps;
    uint32_t bestRtt = UINT32_MAX;
    int badSeconds = 0, goodSeconds = 0;
};
