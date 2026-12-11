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
#include "MoonlightSession.hpp"
#include "emu/LibraryLog.hpp"

#include <borealis.hpp>

#include <chrono>
#include <cstdint>
#include <vector>

#include <switch.h>

namespace keepawake {

namespace {

constexpr int64_t kLookEveryMs = 1000;

class ConsoleApplet : public Applet {
  public:
    bool autoSleepDisabled(bool& disabled) override { return R_SUCCEEDED(appletIsAutoSleepDisabled(&disabled)); }
    bool setAutoSleepDisabled(bool disabled) override { return R_SUCCEEDED(appletSetAutoSleepDisabled(disabled)); }
    bool reportUserActive() override { return R_SUCCEEDED(appletReportUserIsActive()); }
    bool setCpuBoost(bool on) override {
        return R_SUCCEEDED(appletSetCpuBoostMode(on ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal));
    }
    bool setMediaPlaying(bool on) override { return R_SUCCEEDED(appletSetMediaPlaybackState(on)); }
};

// The guard after the applet: at the exit, by any way that runs the static
// destructors (exit() included), the guard puts back what the console had
// before the applet service closes.
ConsoleApplet applet;
Guard guard(applet);
int64_t lastLookMs = -1;
// The app's window is in front (HOME takes it away). Set by the focus event.
bool inFront = true;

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

void sayMedia(Change change) {
    if (change == Change::None)
        return;
    if (change == Change::On)
        emu::liblog::write("screen-on: a stream plays in front");
    else if (change == Change::Off)
        emu::liblog::write("screen-on off: the console sleeps as before");
    else if (change == Change::Unavailable)
        emu::liblog::write("screen-on unavailable: the screen may dim during a stream");
    emu::liblog::flushSoon();
}

// A stream is up (the session is active, until it ends or is lost).
bool streaming() {
    const MoonlightSession* session = MoonlightSession::activeSession();
    return session != nullptr && session->is_active();
}

}  // namespace

void frame() {
    const int64_t now = nowMs();
    if (lastLookMs >= 0 && now >= lastLookMs && now - lastLookMs < kLookEveryMs)
        return;
    lastLookMs = now;
    // Once: the focus of the window, kept for the media state (it lives as long as the app).
    static const bool focusWatched = [] {
        brls::Application::getWindowFocusChangedEvent()->subscribe([](bool focused) { inFront = focused; });
        return true;
    }();
    (void)focusWatched;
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
    // A stream in front: media plays, so the screen stays on and the console does not sleep by itself.
    sayMedia(guard.media(playing(streaming(), inFront), now));
}

void shutdown() {
    // The backlight of the lock mode, then the media, the boost and auto-sleep.
    lockscreen::shutdown();
    sayMedia(guard.releaseMedia());
    sayBoost(guard.releaseBoost());
    say(guard.release(), {});
    // On this thread: the exit may crash right after (the forwarder's 0xD401),
    // before a flush off the UI thread runs.
    emu::liblog::flushNow();
}

}  // namespace keepawake
