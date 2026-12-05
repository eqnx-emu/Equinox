#pragma once

#include <algorithm>
#include <cstdint>

// Picks the clock of the hardware decoder: only as high as the stream needs,
// at the top as soon as decoding a frame takes most of the time between two.
// Pinned, it stays at the top: a lower clock saves battery but each frame
// takes longer to decode, which adds to the delay. Settings > Video >
// Advanced lets the two be compared on the console.
class DecoderClock {
  public:
    // The driver lowers it to the highest clock it has. Same value FFmpeg asks for.
    static constexpr uint32_t kHighest = 4294966296u;

    explicit DecoderClock(int fps = 60, bool atTop = false) : fps(std::max(fps, 1)), pinned(atTop) {}

    // After each frame, with the clock it was decoded at, in Hz. Returns the
    // clock to ask for, or 0 to keep this one.
    uint32_t decoded(uint32_t clock, uint64_t microseconds) {
        top = std::max(top, clock);
        frames++;
        framesAtTop += clock == top;
        clockSum += clock;

        // In cycles, which do not depend on the clock. A few frames together, so
        // that one late wake-up of the thread does not count as a slow decoder.
        last[frames % kSmoothed] = (double)microseconds * clock / 1e6;
        double cycles = 0;
        for (double frame : last)
            cycles += frame / kSmoothed;
        worst = std::max(worst, cycles);

        if (pinned) {
            // Asked once per clock the driver drops to: if it keeps one below
            // the top (heat, power), asking every frame would only block here.
            if (clock == top)
                refused = 0;
            if (clock == top || clock == refused)
                return 0;
            refused = clock;
            return kHighest;
        }

        const double frameCycles = (double)clock / fps;
        if (clock < top && cycles > kTooBusy * frameCycles) {
            worst = waited = 0;
            return kHighest;
        }
        if (++waited < kCalmSeconds * fps)
            return 0;
        const double wanted = std::max(worst * fps / kBusy, kLowest);
        worst = waited = 0;
        // Below the top the driver may have rounded up what was asked.
        if (wanted >= 0.9 * (clock == top ? clock : asked))
            return 0;
        return asked = (uint32_t)wanted;
    }

    [[nodiscard]] float averageMhz() const { return frames ? clockSum / 1e6f / frames : 0; }
    [[nodiscard]] float topPercent() const { return frames ? 100.0f * framesAtTop / frames : 0; }

  private:
    static constexpr int kSmoothed = 4;
    static constexpr int kCalmSeconds = 5;
    static constexpr double kBusy = 0.65;     // of the time between frames, after lowering
    static constexpr double kTooBusy = 0.85;
    static constexpr double kLowest = 180e6;  // FFmpeg's own floor for 720p and 1080p

    int fps;
    bool pinned;
    uint32_t refused = 0;
    uint32_t top = 0, asked = 0, frames = 0, framesAtTop = 0;
    double clockSum = 0;
    double last[kSmoothed] = {};
    double worst = 0;
    int waited = 0;
};
