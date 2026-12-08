#pragma once

// When games were last opened and for how long they were played: the order
// of Home and what it says about them.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct json_t;

struct Played {
    int64_t when = 0; // seconds since the epoch, 0 for never
    bool running = false;
    int64_t seconds = 0; // played in all
    bool ever() const { return running || when > 0; }
};

// The running ones, then the latest opened first. Equals stay in order, and a
// date still to come (the clock was wrong) only says that the game was opened.
std::vector<size_t> playOrder(const std::vector<Played>& games, int64_t now);

// The days since then, by the calendar. Nothing to say after 30, or before now.
std::optional<int> daysSince(int64_t when, int64_t now);

// Whole hours from one hour on, minutes below. Nothing under a minute.
struct PlayTime {
    int64_t amount = 0;
    bool hours = false;
};
std::optional<PlayTime> playTime(int64_t seconds);

// A stream's time in the game: it stops while the menu is over it or the
// console is in the HOME Menu or asleep. Milliseconds from a steady clock.
class PlayClock {
  public:
    void count(bool on, int64_t nowMs);
    int64_t seconds(int64_t nowMs) const;

  private:
    int64_t total = 0, since = -1;
};

// A console game's time, as the runner measured it (paused in its menu, the
// HOME Menu and sleep) and passed back after --played. None when the runner
// did not pass it (an older one) or it is not a number up to a day: missing
// time is better than wrong time.
int64_t runnerSeconds(const std::optional<std::string>& played);

// {"snes": {"<rom file>": 123}}, as settings.json keeps "local_played" and
// "local_play_seconds". What is not a number is left out.
using PlayMap = std::map<std::string, std::map<std::string, int64_t>>;
void readPlayMap(const json_t* object, PlayMap& into);
json_t* writePlayMap(const PlayMap& map);
