#pragma once

// When games were last opened: the order of Home and what it says about them.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

struct Played {
    int64_t when = 0; // seconds since the epoch, 0 for never
    bool running = false;
    bool ever() const { return running || when > 0; }
};

// The running ones, then the latest opened first. Equals stay in order, and a
// date still to come (the clock was wrong) only says that the game was opened.
std::vector<size_t> playOrder(const std::vector<Played>& games, int64_t now);

// The days since then, by the calendar. Nothing to say after 30, or before now.
std::optional<int> daysSince(int64_t when, int64_t now);
