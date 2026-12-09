//
//  keep_awake.cpp
//  Equinox
//

#include "keep_awake.hpp"
#include "lock_screen.hpp"

#include "download_service.hpp"
#include "install_service.hpp"
#include "torrent_service.hpp"
#include "transfers.hpp"
#include "KeepAwake.hpp"
#include "emu/LibraryLog.hpp"

#include <chrono>
#include <cstdint>
#include <vector>

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#endif

namespace keepawake {

namespace {

constexpr int64_t kLookEveryMs = 1000;

#if defined(PLATFORM_SWITCH)
class ConsoleApplet : public Applet {
  public:
    bool autoSleepDisabled(bool& disabled) override { return R_SUCCEEDED(appletIsAutoSleepDisabled(&disabled)); }
    bool setAutoSleepDisabled(bool disabled) override { return R_SUCCEEDED(appletSetAutoSleepDisabled(disabled)); }
    bool reportUserActive() override { return R_SUCCEEDED(appletReportUserIsActive()); }
    bool setCpuBoost(bool on) override {
        return R_SUCCEEDED(appletSetCpuBoostMode(on ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal));
    }
};
#else
// Nothing sleeps on a PC; the lines still go to the log.
class ConsoleApplet : public Applet {
  public:
    bool autoSleepDisabled(bool& disabled) override {
        disabled = false;
        return true;
    }
    bool setAutoSleepDisabled(bool) override { return true; }
    bool reportUserActive() override { return true; }
    bool setCpuBoost(bool) override { return true; }
};
#endif

// The guard after the applet: at the exit, by any way that runs the static
// destructors (exit() included), the guard puts back what the console had
// before the applet service closes.
ConsoleApplet applet;
Guard guard(applet);
int64_t lastLookMs = -1;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

size_t lastTasks = 0;

// Every line here goes to the card at once: they are few, and the ones a test
// misses most when the app does not end cleanly.
void say(Change change, const streamwarn::Active& active) {
    if (change == Change::None)
        return;
    if (change == Change::On)
        emu::liblog::note("keep-awake on: downloads={} install={}", active.downloads, active.install ? 1 : 0);
    else if (change == Change::Off)
        emu::liblog::write("keep-awake off: auto-sleep as before");
    else if (change == Change::Unavailable)
        emu::liblog::write("keep-awake unavailable: auto-sleep stays; the screen is kept on");
    emu::liblog::flushSoon();
}

void sayBoost(Change change) {
    if (change == Change::None)
        return;
    if (change == Change::On)
        emu::liblog::write("cpu-boost on: an install runs");
    else if (change == Change::Off)
        emu::liblog::write("cpu-boost off");
    else if (change == Change::Unavailable)
        emu::liblog::write("cpu-boost unavailable");
    emu::liblog::flushSoon();
}

}  // namespace

void frame() {
    const int64_t now = nowMs();
    if (lastLookMs >= 0 && now >= lastLookMs && now - lastLookMs < kLookEveryMs)
        return;
    lastLookMs = now;
    const bool suspended = transfers::suspended();
    streamwarn::Active active;
    std::vector<InstallStatus> installs;
    if (!suspended) {
        installs = InstallService::instance().snapshot();
        active = keepawake::active(DownloadService::instance().overview(), TorrentService::instance().snapshot(),
                                   installs);
        // A task ended: its last lines to the card, not each progress line.
        const size_t count = tasks(active, installs);
        if (count < lastTasks)
            emu::liblog::flushSoon();
        lastTasks = count;
    }
    say(guard.update(wanted(active, suspended), now), active);
    // A stream or a game: the boost goes at once (it holds the graphics low).
    sayBoost(suspended ? guard.releaseBoost() : guard.boost(boostWanted(installs, false), now));
}

void shutdown() {
    // The backlight of the lock mode, then the boost and auto-sleep.
    lockscreen::shutdown();
    sayBoost(guard.releaseBoost());
    say(guard.release(), {});
    // On this thread: the exit may crash right after (the forwarder's 0xD401),
    // before a flush off the UI thread runs.
    emu::liblog::flushNow();
}

}  // namespace keepawake
