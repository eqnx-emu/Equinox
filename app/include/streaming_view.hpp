//
//  streaming_view.hpp
//  Moonlight
//
//  Created by Даниил Виноградов on 27.05.2021.
//

#pragma once

#include "gestures/fingers_gesture_recognizer.hpp"
#include "keyboard_view.hpp"
#include "launch_intro.hpp"
#include <Settings.hpp>
#include <borealis.hpp>
#include "metrics_hud.hpp"
#include <chrono>
#include <optional>
#include "GameStreamClient.hpp"
#include "MoonlightSession.hpp"
#include "Played.hpp"
#include "two_finger_scroll_recognizer.hpp"

class StreamingView : public brls::Box {
  public:
    StreamingView(const Host& host, const AppInfo& app, bool onlyThis = false);
    ~StreamingView();

    void draw(NVGcontext* vg, float x, float y, float width, float height,
              brls::Style style, brls::FrameContext* ctx) override;
    void onFocusGained() override;
    void onFocusLost() override;
    void onLayout() override;

    void terminate(bool terminateApp);

    bool draw_stats = false;

    Host getHost() { return host; }

    AppInfo getApp() { return app; }

  private:
    Host host;
    AppInfo app;
    MoonlightSession* session = nullptr;
    LaunchIntro intro;
    bool onlyThis = false;
    bool launchedHere = false; // the PC ran no game: closing this one leaves it as it was
    bool starting = false, cancelled = false, shown = false;
    bool heldA = true, heldB = true; // the press that opened the game is not a press here
    brls::Time openedAt = 0;
    Box* keyboardHolder = nullptr;
    KeyboardView* keyboard = nullptr;
    bool blocked = false;
    bool terminated = false;
    bool terminationReported = false;
    bool tempInputLock = false;
    brls::Event<brls::KeyState>::Subscription keysSubscription;
    int touchScrollCounter = 0;
    size_t bottombarDelayTask = -1;
    bool m_use_hdr = false;
    TwoFingerScrollGestureRecognizer* scrollTouchRecognizer = nullptr;
    brls::Event<bool>::Subscription windowFocusSubscription;
    bool windowFocused = true;
    std::string playKey; // PcGames::keyOf of the game streamed, once it streams
    PlayClock playClock;

    void onWindowFocusChanged(bool focused);
    void countPlay();
    void savePlay(bool done);
    void reportTermination();

    std::string buildStatsText();
    void drawMetrics(NVGcontext* vg, float width);
    float estimatedLatencyMs(float* parts = nullptr);
    std::vector<MetricsHud::Item> metricsItems;
    std::chrono::steady_clock::time_point metricsTime{}, metricsFpsTime{};
    size_t metricsShown = 0;
    float metricsShownFps = 0;
    std::string statsText;
    std::chrono::steady_clock::time_point statsTextTime{};
    float statsBounds[4] = {0, 0, 0, 0};

#ifdef __SWITCH__
    std::chrono::steady_clock::time_point lastDrawStart{};
    std::chrono::nanoseconds latchDelay{0};
    std::chrono::nanoseconds latchCeiling{std::chrono::milliseconds(11)};
    size_t latchMissStat = 0;
    void latchBeforeVsync();
    int lastHandheldMode = -1;
#endif

    void open();
    void handleIntro();
    void handleInput();
    void postDebug();
    std::chrono::steady_clock::time_point debugTime{};
    size_t debugShown = 0;
    void adaptBitrate();
    std::chrono::steady_clock::time_point bitrateTime{};
    void handleMarkCombo();
    void handleOverlayCombo();
    void handleMouseInputCombo();
    void addKeyboard();
    void removeKeyboard();
};
