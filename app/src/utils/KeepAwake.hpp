//
//  KeepAwake.hpp
//  Equinox
//
//  While a game downloads or installs, the console must not go to sleep on
//  its own, nor turn its screen off: a sleeping console stops both. Only what
//  the system does by itself is held back; the power button still puts the
//  console to sleep. While a game installs, the processor also runs faster
//  (the boost of loading screens): unpacking it is what takes the time. While
//  a stream plays in front, the console is told media plays (the screen stays
//  on, no sleep by itself). No I/O here: the console's calls come in through
//  Applet, so that the PC tests can play the console.
//

#pragma once

#include "StreamWarning.hpp"

#include <cstdint>
#include <vector>

namespace keepawake {

// An install runs, or one from the card is next. One installing as its torrent
// downloads and Queued waits for that download: it counts through the torrent,
// and not at all when the download stopped (parked).
inline bool installing(const std::vector<InstallStatus>& installs) {
    for (const InstallStatus& install : installs)
        if (install.state == InstallState::Running || (install.state == InstallState::Queued && !install.streamed))
            return true;
    return false;
}

// What transfers, as a stream counts it, but for the installs (installing).
inline streamwarn::Active active(const emu::DlOverview& overview, const std::vector<TorrentStatus>& torrents,
                                 const std::vector<InstallStatus>& installs) {
    streamwarn::Active active = streamwarn::activeTransfers(overview, torrents, installs);
    active.install = installing(installs);
    return active;
}

// Downloading, checking or installing (active). Sharing what is done does not
// count: the console may sleep then. `suspended`: a stream, a game or an
// update has the console; it decides, and the next update after it looks
// again.
inline bool wanted(const streamwarn::Active& active, bool suspended) {
    return !suspended && (active.downloads > 0 || active.install);
}

// An install runs: from its start to its end, once. Also while it waits for
// its torrent's bytes: "Install while downloading" waits between almost every
// block, and `waiting` flips many times a second, so a boost that followed it
// went on and off hundreds of times. Not while it only waits its turn, nor
// during a download alone, nor when `suspended`.
inline bool boostWanted(const std::vector<InstallStatus>& installs, bool suspended) {
    if (suspended)
        return false;
    for (const InstallStatus& install : installs)
        if (install.state == InstallState::Running)
            return true;
    return false;
}

// How many tasks are under way: the downloads, and the installs that run or
// wait their turn. One fewer than at the last look: a task ended, and what the
// log holds goes to the card.
inline size_t tasks(const streamwarn::Active& active, const std::vector<InstallStatus>& installs) {
    size_t count = active.downloads;
    for (const InstallStatus& install : installs)
        if (install.state == InstallState::Running || install.state == InstallState::Queued)
            count++;
    return count;
}

// A stream plays on the screen, and the app is in front: the console keeps the
// screen on while it is shown. Not in the background (HOME): the console then
// decides as usual.
inline bool playing(bool streaming, bool inFront) {
    return streaming && inFront;
}

// The console's calls. False: the call failed.
class Applet {
  public:
    virtual ~Applet() = default;
    virtual bool autoSleepDisabled(bool& disabled) = 0;
    virtual bool setAutoSleepDisabled(bool disabled) = 0;
    virtual bool reportUserActive() = 0;
    // The processor's boost (FastLoad) on, or back to normal.
    virtual bool setCpuBoost(bool on) = 0;
    // Media plays (on) or stopped: the console keeps the screen on and does not
    // sleep by itself while it plays.
    virtual bool setMediaPlaying(bool on) = 0;
};

// Unavailable: auto-sleep could not be turned off (before 5.0.0, or the call
// failed); said once until it works or is no longer wanted. The screen is
// still told the user is there.
enum class Change { None, On, Off, Unavailable };

// Holds the console awake while it is wanted and puts back what it had after;
// the same for the processor's boost and for the media state.
// One thread: the UI thread.
class Guard {
  public:
    // How often the screen is told the user is there.
    static constexpr int64_t kActivityEveryMs = 15000;
    // How long the boost stays on once no install runs.
    static constexpr int64_t kBoostOffAfterMs = 5000;

    explicit Guard(Applet& applet) : applet_(applet) {}
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    ~Guard() {
        release();
        releaseBoost();
        releaseMedia();
    }

    // Now and then. On: auto-sleep was turned off now. Off: what the console
    // had is back. A call that failed is tried again at the next update.
    Change update(bool want, int64_t nowMs) {
        if (!want) {
            unavailableSaid_ = false;
            lastActivityMs_ = -1;
            return release();
        }
        Change change = Change::None;
        if (!held_) {
            bool before = false;
            if (applet_.autoSleepDisabled(before) && applet_.setAutoSleepDisabled(true)) {
                held_ = true;
                before_ = before;
                unavailableSaid_ = false;
                change = Change::On;
            } else if (!unavailableSaid_) {
                unavailableSaid_ = true;
                change = Change::Unavailable;
            }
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

    // On: the boost is on now. Off: back to normal. Unavailable: the call
    // failed (before 7.0.0); said once until it works or is no longer wanted.
    // A failed call is tried again at the next call. Held, it is set again
    // every kActivityEveryMs, in case the system put it back (HOME, sleep).
    // Off only after kBoostOffAfterMs without wanting it (between two
    // packages, the install is not Running for a moment); releaseBoost() is
    // at once (a stream or a game, the exit).
    // On the console, in handheld and on battery (7d6cee10 test), the system
    // itself runs FastLoad as 60 s at 1785 MHz then 15 s at 1020 MHz, the GPU
    // held at its lowest all the while: a cycle of 75.0 s, whatever we do. The
    // 15 s call here does not shorten it; it only brings the boost back after
    // HOME, which drops it to Normal.
    Change boost(bool want, int64_t nowMs) {
        if (!want) {
            boostUnavailableSaid_ = false;
            if (boosted_ && nowMs >= lastWantedMs_ && nowMs - lastWantedMs_ < kBoostOffAfterMs)
                return Change::None;
            return releaseBoost();
        }
        lastWantedMs_ = nowMs;
        if (boosted_) {
            if (nowMs < lastBoostMs_ || nowMs - lastBoostMs_ >= kActivityEveryMs) {
                lastBoostMs_ = nowMs;
                applet_.setCpuBoost(true);
            }
            return Change::None;
        }
        if (!applet_.setCpuBoost(true)) {
            if (boostUnavailableSaid_)
                return Change::None;
            boostUnavailableSaid_ = true;
            return Change::Unavailable;
        }
        boosted_ = true;
        boostUnavailableSaid_ = false;
        lastBoostMs_ = nowMs;
        return Change::On;
    }

    // Back to normal: when no install runs, and at the exit.
    Change releaseBoost() {
        if (!boosted_ || !applet_.setCpuBoost(false))
            return Change::None;
        boosted_ = false;
        return Change::Off;
    }

    bool boosted() const { return boosted_; }

    // On: media is told to play now. Off: told it stopped. Held, it is said
    // again every kActivityEveryMs, in case the system dropped it (HOME, sleep).
    // Unavailable: the call failed; said once until it works or is no longer
    // wanted, and tried again at each call meanwhile.
    Change media(bool want, int64_t nowMs) {
        if (!want) {
            mediaUnavailableSaid_ = false;
            return releaseMedia();
        }
        if (mediaOn_) {
            if (nowMs < lastMediaMs_ || nowMs - lastMediaMs_ >= kActivityEveryMs) {
                lastMediaMs_ = nowMs;
                applet_.setMediaPlaying(true);
            }
            return Change::None;
        }
        if (!applet_.setMediaPlaying(true)) {
            if (mediaUnavailableSaid_)
                return Change::None;
            mediaUnavailableSaid_ = true;
            return Change::Unavailable;
        }
        mediaOn_ = true;
        mediaUnavailableSaid_ = false;
        lastMediaMs_ = nowMs;
        return Change::On;
    }

    // Media stopped: when no stream plays in front, and at the exit.
    Change releaseMedia() {
        if (!mediaOn_ || !applet_.setMediaPlaying(false))
            return Change::None;
        mediaOn_ = false;
        return Change::Off;
    }

    bool mediaOn() const { return mediaOn_; }

  private:
    Applet& applet_;
    bool held_ = false;
    bool boosted_ = false;
    bool boostUnavailableSaid_ = false;
    int64_t lastBoostMs_ = 0;
    int64_t lastWantedMs_ = 0;  // the last time the boost was wanted
    bool before_ = false;  // auto-sleep was off already, before us
    bool unavailableSaid_ = false;
    int64_t lastActivityMs_ = -1;
    bool mediaOn_ = false;
    bool mediaUnavailableSaid_ = false;
    int64_t lastMediaMs_ = 0;
};

}  // namespace keepawake
