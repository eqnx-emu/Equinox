//
//  KeepAwake.hpp
//  Equinox
//
//  While a game downloads or installs, the console must not go to sleep on
//  its own, nor turn its screen off: a sleeping console stops both. Only what
//  the system does by itself is held back; the power button still puts the
//  console to sleep. No I/O here: the console's calls come in through Applet,
//  so that the PC tests can play the console.
//

#pragma once

#include "StreamWarning.hpp"

#include <cstdint>

namespace keepawake {

// Downloading, checking or installing, as a stream counts it. Sharing what is
// done does not count: the console may sleep then. `suspended`: a stream, a
// game or an update has the console; it decides, and the next update after it
// looks again.
inline bool wanted(const streamwarn::Active& active, bool suspended) {
    return !suspended && (active.downloads > 0 || active.install);
}

// The console's calls. False: the call failed.
class Applet {
  public:
    virtual ~Applet() = default;
    virtual bool autoSleepDisabled(bool& disabled) = 0;
    virtual bool setAutoSleepDisabled(bool disabled) = 0;
    virtual bool reportUserActive() = 0;
};

enum class Change { None, On, Off };

// Holds the console awake while it is wanted and puts back what it had after.
// One thread: the UI thread.
class Guard {
  public:
    // How often the screen is told the user is there.
    static constexpr int64_t kActivityEveryMs = 15000;

    explicit Guard(Applet& applet) : applet_(applet) {}
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    ~Guard() { release(); }

    // Now and then. On: auto-sleep was turned off now. Off: what the console
    // had is back. A call that failed is tried again at the next update.
    Change update(bool want, int64_t nowMs) {
        if (!want)
            return release();
        Change change = Change::None;
        if (!held_) {
            bool before = false;
            if (!applet_.autoSleepDisabled(before) || !applet_.setAutoSleepDisabled(true))
                return Change::None;
            held_ = true;
            before_ = before;
            lastActivityMs_ = -1;
            change = Change::On;
        }
        if (lastActivityMs_ < 0 || nowMs < lastActivityMs_ || nowMs - lastActivityMs_ >= kActivityEveryMs) {
            lastActivityMs_ = nowMs;
            applet_.reportUserActive();
        }
        return change;
    }

    // Puts back what the console had: when nothing is left to do, and at the
    // exit, also one by error.
    Change release() {
        if (!held_ || !applet_.setAutoSleepDisabled(before_))
            return Change::None;
        held_ = false;
        return Change::Off;
    }

    bool held() const { return held_; }

  private:
    Applet& applet_;
    bool held_ = false;
    bool before_ = false;  // auto-sleep was off already, before us
    int64_t lastActivityMs_ = -1;
};

}  // namespace keepawake
