#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>

// New frames put on screen, not redraws of the last one, and the longest wait
// for one. Time the screen wasn't drawn (a menu, a sleep, between streams) is
// not a wait for the stream, nor is the wait for the first frame after it (a
// stream starting).
struct ShownFrames {
    using Clock = std::chrono::steady_clock;
    static constexpr auto kNotDrawing = std::chrono::milliseconds(250);

    void drawn(bool fresh, Clock::time_point now) {
        if (now - lastDraw > kNotDrawing)
            waiting = false;
        lastDraw = now;
        if (!fresh)
            return;
        count++;
        if (waiting)
            longestGap = std::max(longestGap, now - lastShown);
        waiting = true;
        lastShown = now;
    }

    // The longest wait since the last call, counting the one still going on.
    std::chrono::nanoseconds takeLongestGap(Clock::time_point now) {
        auto gap = longestGap;
        if (waiting && now - lastDraw <= kNotDrawing)
            gap = std::max(gap, now - lastShown);
        longestGap = {};
        return gap;
    }

    size_t count = 0;

  private:
    Clock::time_point lastDraw{}, lastShown{};
    bool waiting = false;
    std::chrono::nanoseconds longestGap{0};
};
