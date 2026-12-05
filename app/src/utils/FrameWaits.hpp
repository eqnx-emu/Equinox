#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

// How long each shown frame waited between leaving the decoder and being put
// on screen: the delay the frame queue adds, in milliseconds.
class FrameWaits {
  public:
    struct Summary {
        float avg = 0, p95 = 0;
    };

    // Read only in debug mode: without it, the oldest are let go.
    void add(std::chrono::nanoseconds wait) {
        if (waits.size() >= kKept)
            waits.clear();
        waits.push_back(std::chrono::duration<float, std::milli>(wait).count());
    }

    // Since the last call; none when no frame was shown.
    std::optional<Summary> take() {
        if (waits.empty())
            return std::nullopt;
        Summary s;
        for (float w : waits)
            s.avg += w;
        s.avg /= (float)waits.size();
        const auto at = waits.begin() + (std::ptrdiff_t)((waits.size() - 1) * 95 / 100);
        std::nth_element(waits.begin(), at, waits.end());
        s.p95 = *at;
        waits.clear();
        return s;
    }

  private:
    static constexpr size_t kKept = 256;  // about 4 s at 60 fps
    std::vector<float> waits;
};
