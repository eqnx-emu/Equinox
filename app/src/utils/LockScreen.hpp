//
//  LockScreen.hpp
//  Equinox
//
//  The lock mode of a long download: a black screen with only how far it is,
//  touch and buttons ignored but one held button, and the backlight turned
//  down on the console's own screen. This is the policy, without I/O: the
//  services' snapshots, the clock and the backlight come in from outside.
//

#pragma once

#include "install_service.hpp"
#include "torrent_service.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace lockscreen {

constexpr int64_t kHoldMs = 2000;     // + held this long unlocks
constexpr int64_t kRefreshMs = 1000;  // what the screen says, at most this often
// The setting of the backlight while locked: low, but the hint and the
// progress stay readable (0 was too dark on the console). Never above what
// the user had: a lower setting of theirs is kept. The backlight is never
// switched off: should the app die while locked, the screen stays readable.
constexpr float kLowBrightness = 0.22f;

// What the lock sets, from what the user had.
inline float lockedBrightness(float before) { return before < kLowBrightness ? before : kLowBrightness; }

// The setting's choices, in minutes; 0 is off.
constexpr int kDelays[] = {0, 1, 5};
constexpr int kDefaultDelay = 1;

inline int64_t delayMs(int minutes) { return minutes > 0 ? int64_t(minutes) * 60 * 1000 : 0; }

// MARK: - What keeps it locked

// Queued counts, as for the torrent service: the next of a queue is Queued
// while its engine opens, between the end of one download and its own start.
inline bool downloading(const TorrentStatus& torrent) {
    return torrent.state == TorrentState::Running || torrent.state == TorrentState::Verifying ||
           torrent.state == TorrentState::FetchingInfo || torrent.state == TorrentState::Queued;
}

// A streamed install parked without its torrent (Queued) waits for a download
// that does not run: it does not count.
inline bool installing(const InstallStatus& install) {
    return install.state == InstallState::Running || (install.state == InstallState::Queued && !install.streamed);
}

inline bool busy(const std::vector<TorrentStatus>& torrents, const std::vector<InstallStatus>& installs) {
    for (const TorrentStatus& torrent : torrents)
        if (downloading(torrent)) return true;
    for (const InstallStatus& install : installs)
        if (installing(install)) return true;
    return false;
}

// MARK: - What the screen says

struct Shown {
    bool any = false;
    bool install = false;  // the line is an installation's
    std::string name;
    int percent = 0;
    uint64_t bps = 0;
    bool hasPeers = false;
    uint32_t peers = 0;
    int64_t etaSec = -1;  // unknown
    size_t others = 0;    // the other downloads and installations
};

inline int percentOf(uint64_t done, uint64_t total) {
    if (total == 0) return 0;
    const double p = std::floor(double(done) * 100.0 / double(total));
    return p < 0 ? 0 : p > 100 ? 100 : int(p);
}

inline int64_t etaOf(uint64_t done, uint64_t total, uint64_t bps) {
    if (bps == 0 || total == 0 || done >= total) return -1;
    return int64_t((total - done + bps - 1) / bps);
}

// The one followed on the screen: a running installation first, it is the
// last step; else the first download. A streamed install and its torrent are
// one.
inline Shown pick(const std::vector<TorrentStatus>& torrents, const std::vector<InstallStatus>& installs) {
    Shown shown;
    size_t count = 0;
    const InstallStatus* install = nullptr;
    for (const InstallStatus& i : installs) {
        if (!installing(i)) continue;
        bool own = false;  // its torrent is counted with the torrents
        for (const TorrentStatus& t : torrents)
            if (t.id == i.id && downloading(t)) own = true;
        if (!own) count++;
        if (!install && i.state == InstallState::Running && !i.waiting) install = &i;
    }
    const TorrentStatus* torrent = nullptr;
    for (const TorrentStatus& t : torrents) {
        if (!downloading(t)) continue;
        count++;
        // One that moves before one that waits its turn.
        if (!torrent || (torrent->state == TorrentState::Queued && t.state != TorrentState::Queued)) torrent = &t;
    }
    if (install) {
        shown.any = true;
        shown.install = true;
        shown.name = install->name;
        shown.percent = percentOf(install->bytesDone, install->bytesTotal);
        shown.bps = install->writeBps;
        shown.etaSec = etaOf(install->bytesDone, install->bytesTotal, install->writeBps);
        for (const TorrentStatus& t : torrents)
            if (t.id == install->id && downloading(t)) {
                shown.hasPeers = true;
                shown.peers = t.peers;
            }
    } else if (torrent) {
        shown.any = true;
        shown.name = torrent->name;
        shown.percent = percentOf(torrent->bytesDone, torrent->bytesTotal);
        shown.bps = torrent->downBps;
        shown.hasPeers = true;
        shown.peers = torrent->peers;
        shown.etaSec = etaOf(torrent->bytesDone, torrent->bytesTotal, torrent->downBps);
    } else {
        for (const InstallStatus& i : installs)
            if (installing(i)) {
                shown.any = true;
                shown.install = true;
                shown.name = i.name;
                shown.percent = percentOf(i.bytesDone, i.bytesTotal);
                break;
            }
    }
    shown.others = count > 0 ? count - 1 : 0;
    return shown;
}

// MARK: - Locking by itself

// The room open on the screen, something running and no input: after the
// delay, it locks. Any input, or anything that stops it from locking, starts
// the count again.
class Idle {
  public:
    // True once the delay has passed.
    bool update(bool input, bool eligible, int64_t delay, int64_t nowMs) {
        if (input || !eligible || delay <= 0 || since_ < 0 || nowMs < since_) {
            since_ = nowMs;
            return false;
        }
        if (nowMs - since_ < delay) return false;
        since_ = nowMs;
        return true;
    }
    void reset(int64_t nowMs) { since_ = nowMs; }

  private:
    int64_t since_ = -1;
};

// MARK: - Unlocking

// The button must be seen up once after the lock: the press that locked, or
// one held from before, does not unlock.
class Hold {
  public:
    bool update(bool down, int64_t nowMs) {
        if (!down) {
            armed_ = true;
            since_ = -1;
            return false;
        }
        if (!armed_) return false;
        if (since_ < 0 || nowMs < since_) since_ = nowMs;
        return nowMs - since_ >= kHoldMs;
    }
    // 0 to 1, for the bar under the hint.
    float progress(int64_t nowMs) const {
        if (since_ < 0 || nowMs < since_) return 0;
        const float k = float(nowMs - since_) / float(kHoldMs);
        return k > 1 ? 1 : k;
    }
    void reset() {
        armed_ = false;
        since_ = -1;
    }

  private:
    bool armed_ = false;
    int64_t since_ = -1;
};

// MARK: - The backlight

class Backlight {
  public:
    virtual ~Backlight() = default;
    virtual bool brightness(float& value) = 0;
    virtual bool setBrightness(float value) = 0;
    virtual bool autoBrightness(bool& on) = 0;
    virtual bool setAutoBrightness(bool on) = 0;
};

// What the console had before: put back on every way out.
struct Saved {
    float brightness = 1;
    bool autoOn = false;
};

enum class Change { None, Dimmed, Restored, Unavailable };

// Turns the backlight down while wanted, and back to what it was. Unavailable
// is said once per lock; then it stays as the console has it.
class Dimmer {
  public:
    explicit Dimmer(Backlight& backlight) : backlight_(backlight) {}
    ~Dimmer() { restore(); }
    Dimmer(const Dimmer&) = delete;
    Dimmer& operator=(const Dimmer&) = delete;

    // `want`: locked, on the console's own screen, the app in front.
    Change update(bool want) { return want ? dim() : restore(); }

    Change dim() {
        if (dimmed_ || failed_) return Change::None;
        Saved before;
        if (!backlight_.brightness(before.brightness)) return fail();
        if (!backlight_.autoBrightness(before.autoOn)) before.autoOn = false;
        // With it on, the sensor would raise the light again.
        if (before.autoOn) backlight_.setAutoBrightness(false);
        if (!backlight_.setBrightness(lockedBrightness(before.brightness))) {
            if (before.autoOn) backlight_.setAutoBrightness(true);
            return fail();
        }
        saved_ = before;
        dimmed_ = true;
        return Change::Dimmed;
    }

    Change restore() {
        if (!dimmed_) return Change::None;
        dimmed_ = false;
        backlight_.setBrightness(saved_.brightness);
        if (saved_.autoOn) backlight_.setAutoBrightness(true);
        return Change::Restored;
    }

    // A new lock may try again after a failure.
    void newLock() { failed_ = false; }
    bool dimmed() const { return dimmed_; }
    const Saved& saved() const { return saved_; }

  private:
    Backlight& backlight_;
    Saved saved_;
    bool dimmed_ = false;
    bool failed_ = false;

    Change fail() {
        failed_ = true;
        return Change::Unavailable;
    }
};

// MARK: - After a crash

// While dimmed, what to put back is also on the card: should the app die
// locked, the next start puts it back. "0.7500 1": brightness, auto on.
inline std::string formatSaved(const Saved& saved) {
    char text[32];
    std::snprintf(text, sizeof text, "%.4f %d", double(saved.brightness), saved.autoOn ? 1 : 0);
    return text;
}

inline bool parseSaved(const std::string& text, Saved& saved) {
    const char* begin = text.c_str();
    char* end = nullptr;
    const float brightness = std::strtof(begin, &end);
    if (end == begin || !std::isfinite(brightness) || brightness < 0 || brightness > 1) return false;
    const char* rest = end;
    while (*rest == ' ') rest++;
    if (*rest != '0' && *rest != '1') return false;
    saved.brightness = brightness;
    saved.autoOn = *rest == '1';
    return true;
}

// Only while the light is still the one the lock set: a light the user has
// moved since is theirs.
inline bool shouldRecover(float current, const Saved& saved) {
    return std::fabs(current - lockedBrightness(saved.brightness)) < 0.01f;
}

}  // namespace lockscreen
