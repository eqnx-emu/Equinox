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

// What the console logged of Equinox while a game ran in it: Equinox lost or
// got back the focus (the HOME Menu), or the console slept or woke. Seconds
// since the epoch, on the user's clock.
struct FocusEvent {
    enum Kind { In, Out, Power } kind;
    int64_t when;
};

// A console game's time, from its opening to now, oldest events first: it
// stops while Equinox is out of focus, and from any power event (the console
// slept or woke, however many it logs) until Equinox is in focus again. None
// when the events do not fit (out of order, after now) or it adds up to more
// than a day: missing time is better than wrong time.
int64_t activeSeconds(const std::vector<FocusEvent>& events, int64_t opened, int64_t now);

// {"snes": {"<rom file>": 123}}, as settings.json keeps "local_played" and
// "local_play_seconds". What is not a number is left out.
using PlayMap = std::map<std::string, std::map<std::string, int64_t>>;
void readPlayMap(const json_t* object, PlayMap& into);
json_t* writePlayMap(const PlayMap& map);
