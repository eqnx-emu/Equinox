//
//  lock_screen.cpp
//  Equinox
//

#include "lock_screen.hpp"

#if defined(EQX_EMU_UI)

#include "LockScreen.hpp"
#include "Settings.hpp"
#include "install_service.hpp"
#include "look.hpp"
#include "torrent_rows.hpp"
#include "torrent_service.hpp"
#include "transfers.hpp"
#include "emu/LibraryLog.hpp"

#include <borealis.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#endif

using namespace brls;

namespace lockscreen {

namespace {

// Locked, the screen changes once a second; the hold bar still moves.
constexpr size_t kLockedFps = 10;
// The room counts as open for this long after its last draw.
constexpr int64_t kRoomSeenMs = 500;
// So that nothing stays lit on the same pixels for hours (OLED).
constexpr int64_t kShiftEveryMs = 60 * 1000;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

#if defined(PLATFORM_SWITCH)
// The lbl service: the brightness setting of the console's own screen, from
// 0 to 1. Only the current setting changes, never the saved one
// (lblSaveCurrentSetting is not called): a restart of the console brings back
// the user's.
class ConsoleBacklight : public Backlight {
  public:
    ~ConsoleBacklight() override { close(); }
    void close() {
        if (open_) lblExit();
        open_ = false;
    }
    bool brightness(float& value) override { return open() && R_SUCCEEDED(lblGetCurrentBrightnessSetting(&value)); }
    bool setBrightness(float value) override {
        return open() && R_SUCCEEDED(lblSetCurrentBrightnessSetting(value)) &&
               R_SUCCEEDED(lblApplyCurrentBrightnessSettingToBacklight());
    }
    bool autoBrightness(bool& on) override { return open() && R_SUCCEEDED(lblIsAutoBrightnessControlEnabled(&on)); }
    bool setAutoBrightness(bool on) override {
        return open() && R_SUCCEEDED(on ? lblEnableAutoBrightnessControl() : lblDisableAutoBrightnessControl());
    }

  private:
    bool open_ = false;
    bool open() {
        if (!open_) open_ = R_SUCCEEDED(lblInitialize());
        return open_;
    }
};

// On the TV the console's screen is off: only the black screen.
bool onTv() { return appletGetOperationMode() == AppletOperationMode_Console; }
#else
// A PC has no backlight of its own.
class ConsoleBacklight : public Backlight {
  public:
    void close() {}
    bool brightness(float&) override { return false; }
    bool setBrightness(float) override { return false; }
    bool autoBrightness(bool&) override { return false; }
    bool setAutoBrightness(bool) override { return false; }
};

bool onTv() { return true; }
#endif

// The dimmer after the backlight: at the exit, by any way that runs the static
// destructors, the dimmer puts the light back before the service closes.
ConsoleBacklight backlight;
Dimmer dimmer(backlight);

class LockView;
Activity* activity = nullptr;
bool isLocked = false;
bool blocked = false;     // our token of blockInputs
bool pendingPop = false;  // unlocked under another activity: popped once in front again
bool focused = true;
bool started = false;
Idle idle;
Hold hold;
int64_t roomSeen = -1;
int64_t lastRead = -1;
bool lastBusy = false;
std::vector<TorrentStatus> torrents;
std::vector<InstallStatus> installs;
std::terminate_handler previousTerminate = nullptr;
#if defined(PLATFORM_SWITCH)
AppletHookCookie hookCookie;
#endif

std::string markerPath() { return Settings::instance().working_dir() + "/lock_backlight"; }

void writeMarker(const Saved& saved) {
    if (std::FILE* file = std::fopen(markerPath().c_str(), "wb")) {
        const std::string text = formatSaved(saved);
        std::fwrite(text.data(), 1, text.size(), file);
        std::fclose(file);
    }
}

void removeMarker() { std::remove(markerPath().c_str()); }

void say(Change change) {
    if (change == Change::Dimmed) {
        writeMarker(dimmer.saved());
        emu::liblog::note("lock-screen backlight down: was={:.2f} auto={}", dimmer.saved().brightness,
                          dimmer.saved().autoOn ? 1 : 0);
    } else if (change == Change::Restored) {
        removeMarker();
        emu::liblog::write("lock-screen backlight restored");
    } else if (change == Change::Unavailable) {
        emu::liblog::write("lock-screen backlight unavailable: only the black screen");
    }
    // The lock lines go to the card at once: few, and missed most after an
    // exit that did not end cleanly.
    if (change != Change::None) emu::liblog::flushSoon();
}

// The light as it should be now: down only while locked, on the console's
// own screen, with the app in front.
void apply() { say(dimmer.update(isLocked && focused && !onTv())); }

void read(int64_t now) {
    if (lastRead >= 0 && now >= lastRead && now - lastRead < kRefreshMs) return;
    lastRead = now;
    torrents = TorrentService::instance().snapshot();
    installs = InstallService::instance().snapshot();
    lastBusy = lockscreen::busy(torrents, installs);
}

bool anyInput() {
    const ControllerState& state = Application::getControllerState();
    for (int i = 0; i < _BUTTON_MAX; i++)
        if (state.buttons[i]) return true;
    for (int i = 0; i < _AXES_MAX; i++)
        if (std::fabs(state.axes[i]) > 0.5f) return true;
    for (const TouchState& touch : Application::currentTouchState)
        if (touch.phase != TouchPhase::NONE) return true;
    return false;
}

bool inFront(Activity* which) {
    const std::vector<Activity*> stack = Application::getActivitiesStack();
    return !stack.empty() && stack.back() == which;
}

bool inStack(Activity* which) {
    for (Activity* one : Application::getActivitiesStack())
        if (one == which) return true;
    return false;
}

std::string etaText(int64_t seconds) {
    if (seconds < 60) return brls::getStr("lock/seconds", seconds);
    const int64_t minutes = (seconds + 59) / 60;
    if (minutes < 60) return brls::getStr("lock/minutes", minutes);
    return brls::getStr("lock/hours", minutes / 60, fmt::format("{:02d}", minutes % 60));
}

const char* kBetween = "  ·  ";

class LockView : public Box {
  public:
    LockView() {
        setFocusable(true);
        setHideHighlight(true);
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
              FrameContext* ctx) override {
        const int64_t now = nowMs();
        if (shownAt < 0 || now < shownAt || now - shownAt >= kRefreshMs) {
            shownAt = now;
            refresh();
        }
        look::rect(vg, x, y, width, height, nvgRGB(0, 0, 0));
        // A few pixels each minute, in a small square.
        const int64_t step = (now / kShiftEveryMs) % 9;
        const float dx = float(step % 3 - 1) * 8, dy = float(step / 3 - 1) * 8;
        const float cx = x + width / 2 + dx, top = y + dy;
        // Light on black: readable at the lock's low backlight.
        const NVGcolor ink = nvgRGB(225, 225, 225), faint = nvgRGB(160, 160, 160);

        look::text(vg, look::elided(vg, name, 40, look::boldFont(), width - 240), cx, top + height * 0.24f, 40,
                   look::boldFont(), ink, NVG_ALIGN_CENTER);
        look::shape(vg, percent, cx, top + height * 0.44f, 200, ink);
        look::text(vg, rate, cx, top + height * 0.64f, 36, look::textFont(), ink, NVG_ALIGN_CENTER);
        look::text(vg, eta, cx, top + height * 0.72f, 36, look::textFont(), ink, NVG_ALIGN_CENTER);
        if (!others.empty())
            look::text(vg, others, cx, top + height * 0.79f, 28, look::textFont(), faint, NVG_ALIGN_CENTER);

        drawHint(vg, x + width / 2, y + height, now);
    }

  private:
    // How to unlock: always shown, in the same place (centred at the bottom,
    // not moved with the rest), with the + button drawn before it. While +
    // is held, the bar under it fills in the 2 s.
    void drawHint(NVGcontext* vg, float cx, float bottom, int64_t now) {
        const NVGcolor light = nvgRGB(240, 240, 240), track = nvgRGB(90, 90, 90);
        const std::string hint = "lock/hold"_i18n;
        const float size = 40, baseline = bottom - 72, radius = 24, gap = 16;
        const float textWidth = look::measure(vg, hint, size, look::boldFont());
        const float left = cx - (radius * 2 + gap + textWidth) / 2;
        const float iconX = left + radius, iconY = baseline - size * 0.35f;
        nvgBeginPath(vg);
        nvgCircle(vg, iconX, iconY, radius);
        nvgStrokeColor(vg, light);
        nvgStrokeWidth(vg, 3);
        nvgStroke(vg);
        look::rect(vg, iconX - 11, iconY - 2, 22, 4, light);
        look::rect(vg, iconX - 2, iconY - 11, 4, 22, light);
        look::text(vg, hint, left + radius * 2 + gap, baseline, size, look::boldFont(), light, NVG_ALIGN_LEFT);

        const float progress = hold.progress(now);
        if (progress > 0) {
            const float bar = 480, barY = bottom - 44;
            look::rect(vg, cx - bar / 2, barY, bar, 10, track);
            look::rect(vg, cx - bar / 2, barY, bar * progress, 10, light);
        }
    }


    int64_t shownAt = -1;
    std::string name, percent, rate, eta, others;

    void refresh() {
        const Shown shown = pick(torrents, installs);
        name = shown.any ? (shown.install ? "lock/installing"_i18n : "lock/downloading"_i18n) + ": " + shown.name : "";
        percent = shown.any ? brls::getStr("downloads/percent", shown.percent) : "";
        rate = shown.bps > 0 ? brls::getStr("torrents/speed", torrentSizeText(shown.bps)) : "";
        if (shown.hasPeers)
            rate += (rate.empty() ? "" : kBetween) +
                    brls::getStr(shown.peers == 1 ? "torrents/peers_one" : "torrents/peers", shown.peers);
        eta = shown.etaSec >= 0 ? brls::getStr("lock/eta", etaText(shown.etaSec)) : "";
        others = shown.others > 0 ? brls::getStr("lock/others", shown.others) : "";
    }
};

void lockNow(const char* by) {
    if (isLocked || !lastBusy || transfers::suspended()) return;
    // One left under a dialog is popped first.
    if (pendingPop && inFront(activity)) Application::popActivity(TransitionAnimation::NONE);
    pendingPop = false;
    activity = new Activity(new LockView());
    Application::pushActivity(activity, TransitionAnimation::NONE);
    Application::blockInputs(true);
    blocked = true;
    Application::setLimitedFPS(kLockedFps);
    hold.reset();
    dimmer.newLock();
    isLocked = true;
    emu::liblog::note("lock-screen on: by={} tv={}", by, onTv() ? 1 : 0);
    emu::liblog::flushSoon();
    apply();
}

void unlock(const char* why) {
    if (!isLocked) return;
    isLocked = false;
    apply();
    if (blocked) Application::unblockInputs();
    blocked = false;
    Application::setLimitedFPS(0);
    if (inFront(activity)) {
        Application::popActivity(TransitionAnimation::NONE);
        activity = nullptr;
    } else {
        pendingPop = true;
    }
    idle.reset(nowMs());
    emu::liblog::note("lock-screen off: by={}", why);
    emu::liblog::flushSoon();
}

void tick() {
    const int64_t now = nowMs();
    read(now);
    if (pendingPop) {
        if (!inStack(activity)) {
            activity = nullptr;
            pendingPop = false;
        } else if (inFront(activity)) {
            Application::popActivity(TransitionAnimation::NONE);
            activity = nullptr;
            pendingPop = false;
        }
    }
    if (!isLocked) {
        const bool room = roomSeen >= 0 && now >= roomSeen && now - roomSeen < kRoomSeenMs;
        const bool eligible = room && lastBusy && focused && !pendingPop && !transfers::suspended();
        if (idle.update(anyInput(), eligible, delayMs(Settings::instance().lock_screen_minutes()), now))
            lockNow("idle");
        return;
    }
    // A dialog came over it: it wants the user, at full light.
    if (!inFront(activity)) return unlock("covered");
    if (!lastBusy) return unlock("done");
    if (transfers::suspended()) return unlock("suspended");
    if (hold.update(Application::getControllerState().buttons[BUTTON_START], now)) return unlock("hold");
    apply();
}

#if defined(PLATFORM_SWITCH)
// Back from sleep: the light is put back, then down again from what the
// console has now, while still wanted.
void onApplet(AppletHookType hook, void*) {
    if (hook != AppletHookType_OnResume) return;
    say(dimmer.restore());
    dimmer.newLock();
    apply();
}
#endif

// A crash that ends in std::terminate still puts the light back.
[[noreturn]] void onTerminate() {
    dimmer.restore();
    if (previousTerminate) previousTerminate();
    std::abort();
}

// The last session died locked: the light it left down comes back, unless the
// user has moved it since.
void recover() {
    std::FILE* file = std::fopen(markerPath().c_str(), "rb");
    if (!file) return;
    char text[64] = {};
    const size_t got = std::fread(text, 1, sizeof text - 1, file);
    std::fclose(file);
    removeMarker();
    Saved saved;
    float current = 1;
    if (!parseSaved(std::string(text, got), saved) || !backlight.brightness(current) ||
        !shouldRecover(current, saved))
        return;
    backlight.setBrightness(saved.brightness);
    if (saved.autoOn) backlight.setAutoBrightness(true);
    emu::liblog::note("lock-screen backlight recovered: {:.2f}", saved.brightness);
    emu::liblog::flushSoon();
}

}  // namespace

void start() {
    if (started) return;
    started = true;
    recover();
    previousTerminate = std::set_terminate(onTerminate);
    // Never unsubscribed: they live as long as the app.
    Application::getRunLoopEvent()->subscribe([] { tick(); });
    // HOME, a library applet or sleep: the light comes back at once; down
    // again when the app is in front and still locked.
    Application::getWindowFocusChangedEvent()->subscribe([](bool inFocus) {
        focused = inFocus;
        apply();
    });
#if defined(PLATFORM_SWITCH)
    appletHook(&hookCookie, onApplet, nullptr);
#endif
}

void shutdown() {
    if (!started) return;
    started = false;
#if defined(PLATFORM_SWITCH)
    appletUnhook(&hookCookie);
#endif
    if (isLocked) emu::liblog::write("lock-screen off: by=exit");
    isLocked = false;
    say(dimmer.restore());
    backlight.close();
}

void lock() {
    read(nowMs());
    lockNow("hand");
}

bool locked() { return isLocked; }

bool busy() {
    read(nowMs());
    return lastBusy;
}

void roomShown() { roomSeen = nowMs(); }

}  // namespace lockscreen

#else

namespace lockscreen {
void start() {}
void shutdown() {}
void lock() {}
bool locked() { return false; }
bool busy() { return false; }
void roomShown() {}
}  // namespace lockscreen

#endif  // EQX_EMU_UI
