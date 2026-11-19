//
//  streaming_view.cpp
//  Moonlight
//
//  Created by Даниил Виноградов on 27.05.2021.
//

#ifdef __SWITCH__
#include <borealis/platforms/switch/switch_input.hpp>
#endif

#include "streaming_view.hpp"
#include "AVFrameHolder.hpp"
#include "DebugMode.hpp"
#include "InputManager.hpp"
#include "PcGames.hpp"
#include "StreamClock.hpp"
#include "click_gesture_recognizer.hpp"
#include "helper.hpp"
#include "ingame_overlay_view.hpp"
#include "streaming_input_overlay.hpp"
#include "two_finger_scroll_recognizer.hpp"
#include <Limelight.h>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <thread>
#include <nanovg.h>

#if defined(__SDL3__)
#include <SDL3/SDL.h>
#elif defined(__SDL2__)
#include <SDL2/SDL.h>
#endif

using namespace brls;
using namespace brls::literals;

namespace {
// Closes the `count` activities on top, one after the other, then runs `then`.
void popActivities(size_t count, std::function<void()> then) {
    if (count == 0)
        return then();
    Application::popActivity(TransitionAnimation::FADE, [count, then] { popActivities(count - 1, then); });
}
} // namespace


void setBottomBarStatus(const char *value) {
#if defined(__SDL2__) || defined(__SDL3__)
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, value);
#endif
}

void overrideButtonsIfNeeded(bool value) {
#ifdef PLATFORM_SWITCH
    ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setScreenshotButtonOverrideMode(ButtonOverrideMode::NONE);
    ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setHomeButtonOverrideMode(ButtonOverrideMode::NONE);
    if (!value) return;

    switch (Settings::instance().get_overlay_system_button()) {
        case ButtonOverrideType::NONE: break;
        case ButtonOverrideType::HOME:
            ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setHomeButtonOverrideMode(ButtonOverrideMode::CUSTOM_EVENT);
            break;  
        case ButtonOverrideType::SCREENSHOT:
            ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setScreenshotButtonOverrideMode(ButtonOverrideMode::CUSTOM_EVENT);
            break;
    }

    switch (Settings::instance().get_guide_system_button()) {
        case ButtonOverrideType::NONE: break;
        case ButtonOverrideType::HOME:
            ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setHomeButtonOverrideMode(ButtonOverrideMode::GUIDE_BUTTON);
            break;  
        case ButtonOverrideType::SCREENSHOT:
            ((SwitchInputManager*) brls::Application::getPlatform()->getInputManager())->setScreenshotButtonOverrideMode(ButtonOverrideMode::GUIDE_BUTTON);
            break;
    }
#endif
}

StreamingView::StreamingView(const Host& host, const AppInfo& app, bool onlyThis)
    : host(host), app(app), intro(app.name), onlyThis(onlyThis), openedAt(getCPUTimeUsec()) {
    Application::getPlatform()->disableScreenDimming(true);
    MoonlightInputManager::instance().startControllerPolling();

    setFocusable(true);
    setHideHighlight(true);

    keyboardHolder = new Box(Axis::COLUMN);
    keyboardHolder->detach();
    keyboardHolder->setJustifyContent(JustifyContent::FLEX_END);
    keyboardHolder->setAlignItems(AlignItems::STRETCH);
    addView(keyboardHolder);

    session = new MoonlightSession(host.preferred_address(), app.app_id);
    if (streamclock::instance().begin(Settings::instance().sysclk_stream()))
        brls::Logger::info("sys-clk: CPU and GPU raised for the stream");
    open();

    // Subscribed once here, not in onFocusGained, which runs again every time
    // an overlay closes.
    windowFocusSubscription =
        Application::getWindowFocusChangedEvent()->subscribe(
            [this](bool focused) { this->onWindowFocusChanged(focused); });

    MoonlightInputManager::instance().reloadButtonMappingLayout();

    static bool lMouseKeyGate = false;
    static bool lMouseKeyUsed = false;
    addGestureRecognizer(new FingersGestureRecognizer([](){
                             return Settings::instance().get_keyboard_fingers();
                         }, [this] { addKeyboard(); }));

    addGestureRecognizer(
        new ClickGestureRecognizer(1, [](TapGestureStatus status) {
            if (Settings::instance().touchscreen_mouse_mode()) return;

            if (status.state == brls::GestureState::END) {
                Logger::debug("Left mouse click");
                MoonlightInputManager::leftMouseClick();
                lMouseKeyGate = true;
                delay(200, [] { lMouseKeyGate = false; });
            }
        }));

    addGestureRecognizer(
        new ClickGestureRecognizer(2, [](TapGestureStatus status) {
            if (Settings::instance().touchscreen_mouse_mode()) return;

            if (status.state == brls::GestureState::END) {
                Logger::debug("Right mouse click");
                MoonlightInputManager::rightMouseClick();
            }
        }));

    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound* sound) {
            static bool overlayTriggered = false;

            // Close keyboard by swiping outside of it
            if (status.state == brls::GestureState::START) {
                removeKeyboard();
                overlayTriggered = false;
            }

            // Open overlay by swipe from left screen corner
            bool hasControllers = Application::getPlatform()->getInputManager()->getControllersConnectedCount() > 0;
            if (!hasControllers && !overlayTriggered && status.state == brls::GestureState::STAY && status.startPosition.x < 100 && status.position.x > 200) {
                overlayTriggered = true;
                auto overlay = new IngameOverlay(this);
                Application::pushActivity(new Activity(overlay));
            }

            if (Settings::instance().touchscreen_mouse_mode()) return;

            if (status.state == brls::GestureState::UNSURE && lMouseKeyGate) {
                lMouseKeyGate = false;
                lMouseKeyUsed = true;
            } else if (status.state == brls::GestureState::START) {
                if (lMouseKeyUsed) {
//                    Logger::debug("Pressed key at {}", status.state);
                    LiSendMouseButtonEvent(BUTTON_ACTION_PRESS,
                                           BUTTON_MOUSE_LEFT);
                }
            } else if (status.state == brls::GestureState::STAY) {
                brls::RawMouseState mouseState;
                Application::getPlatform()->getInputManager()->updateMouseStates(&mouseState);
                // Dirty hack to not update pan if mouse left button is pressed, because pan gesture recognizer will append its speed with raw mouse value
                // Need to improve gesture recognizers to determine the input source and ignore it for mouse
                if (!mouseState.leftButton) {
                    MoonlightInputManager::instance().updateTouchScreenPanDelta(
                            status);
                }
            } else if (lMouseKeyUsed) {
//                Logger::debug("Release key at {}", status.state);
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE,
                                       BUTTON_MOUSE_LEFT);
                lMouseKeyUsed = false;
            }
        },
        PanAxis::ANY));

    scrollTouchRecognizer = new TwoFingerScrollGestureRecognizer(
            [this](TwoFingerScrollState state) {
                if (Settings::instance().touchscreen_mouse_mode()) return;

                if (state.state == brls::GestureState::START)
                    this->touchScrollCounter = 0;

                int threshold = int(state.delta.y / 25);
                if (threshold != this->touchScrollCounter) {
                    Logger::debug("Scroll on: {}",
                                  threshold - this->touchScrollCounter);
                    int invert = Settings::instance().swap_mouse_scroll() ? -1 : 1;
                    char scrollCount = threshold - this->touchScrollCounter;
                    LiSendScrollEvent(scrollCount * invert);
                    this->touchScrollCounter = threshold;
                }
            });
    addGestureRecognizer(scrollTouchRecognizer);

    keysSubscription =
        Application::getPlatform()
            ->getInputManager()
            ->getKeyboardKeyStateChanged()
            ->subscribe([this, host, app](brls::KeyState state) {
                if (state.key == BRLS_KBD_KEY_ESCAPE) {
                    static std::chrono::high_resolution_clock::time_point
                        clock_counter;
                    static bool buttonState = false;
                    static bool used = false;

                    auto duration =
                        std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::high_resolution_clock::now() -
                            clock_counter);

                    if (!buttonState && state.pressed) {
                        buttonState = true;
                        clock_counter =
                            std::chrono::high_resolution_clock::now();
                    } else if (buttonState && !state.pressed) {
                        buttonState = false;
                        used = false;
                    } else if (buttonState && duration.count() >= 2 && !used) {
                        used = true;

                        auto overlay = new IngameOverlay(this);
                        Application::pushActivity(new Activity(overlay));
                    }
                }
            });
}

void StreamingView::open() {
    starting = true;
    ASYNC_RETAIN
    GameStreamClient::instance().connect(
        host, [ASYNC_TOKEN](GSResult<SERVER_DATA> result) {
            ASYNC_RELEASE
            if (cancelled) {
                terminate(false);
                return;
            }
            const int running = result.isSuccess() ? result.value().currentGame : 0;
            if (!result.isSuccess() || (onlyThis && running != 0 && running != this->app.app_id)) {
                starting = false;
                intro.fail(result.isSuccess() ? "app_list/another_running"_i18n : result.error());
                return;
            }
            launchedHere = running == 0;

            session->set_address(
                GameStreamClient::instance().active_address(this->host));

            ASYNC_RETAIN
            // The PC goes on with the game it runs, if any.
            const int opened = running != 0 ? running : this->app.app_id;
            session->start([ASYNC_TOKEN, opened](GSResult<bool> result) {
                ASYNC_RELEASE
                starting = false;
                if (cancelled) {
                    terminate(launchedHere && session->launched());
                    return;
                }
                if (!result.isSuccess()) {
                    intro.fail(result.error());
                    return;
                }
                playKey = PcGames::keyOf(this->host, opened);
                countPlay();
                Settings::instance().set_last_played("pc", playKey, (int64_t)std::time(nullptr));
                Settings::instance().save();
            }, result.value().isSunshine());
        });
}

// Buttons go to the game only once it shows: until then A tries again after
// a failure and B goes back, ending the start in progress.
void StreamingView::handleIntro() {
    ControllerState pad;
    Application::getPlatform()->getInputManager()->updateUnifiedControllerState(&pad);
    const bool a = pad.buttons[InputManager::mapControllerState(BUTTON_A)];
    const bool b = pad.buttons[InputManager::mapControllerState(BUTTON_B)];
    const bool pressedA = a && !heldA, pressedB = b && !heldB;
    heldA = a;
    heldB = b;
    if (intro.failed()) {
        if (pressedA) {
            intro.retry();
            openedAt = getCPUTimeUsec();
            open();
        } else if (pressedB) {
            terminate(launchedHere && session->launched());
        }
    } else if (cancelled && starting) {
        // LiStartConnection clears an interruption that came just before it.
        session->interrupt();
    } else if (pressedB && !cancelled) {
        cancelled = true;
        intro.cancel();
        // A start in progress ends in its callback, which closes what it opened.
        if (starting)
            session->interrupt();
        else
            terminate(launchedHere);
    }
}

// Only the game counts: not the menus over it (they take the focus), the
// HOME Menu or sleep.
void StreamingView::countPlay() {
    playClock.count(!playKey.empty() && !terminated && focused && windowFocused, getCPUTimeUsec() / 1000);
}

// Kept on each trip to the HOME Menu or sleep too, so a crash or a flat
// battery there loses nothing.
void StreamingView::savePlay(bool done) {
    if (playKey.empty())
        return;
    countPlay();
    const int64_t seconds = playClock.seconds(getCPUTimeUsec() / 1000);
    playClock = PlayClock();
    countPlay();
    if (seconds > 0) {
        Settings::instance().add_play_seconds("pc", playKey, seconds);
        Settings::instance().save();
    }
    if (done)
        playKey.clear();
}

void StreamingView::onFocusGained() {
    Box::onFocusGained();
    countPlay();

    MoonlightInputManager::instance().setInputEnabled(true);

    if (!blocked) {
        blocked = true;
        Application::blockInputs(true);
    }

    tempInputLock = true;
    ASYNC_RETAIN
    delay(300, [ASYNC_TOKEN]() {
        ASYNC_RELEASE
        this->tempInputLock = false;
    });

    Application::getPlatform()->getInputManager()->setPointerLock(true);

    overrideButtonsIfNeeded(true);
    setBottomBarStatus("1");

    scrollTouchRecognizer->forceReset();
}

void StreamingView::onFocusLost() {
    Box::onFocusLost();
    countPlay();

    MoonlightInputManager::instance().setInputEnabled(false);
    MoonlightInputManager::instance().dropInput();

    if (blocked) {
        blocked = false;
        Application::unblockInputs();
    }

    removeKeyboard();
    Application::getPlatform()->getInputManager()->setPointerLock(false);

    overrideButtonsIfNeeded(false);
    setBottomBarStatus("2");

    if (bottombarDelayTask != -1)
        cancelDelay(bottombarDelayTask);
}

void StreamingView::onWindowFocusChanged(bool focused) {
    if (windowFocused == focused)
        return;

    windowFocused = focused;
    if (focused)
        countPlay();
    else
        savePlay(false);
    Logger::info("StreamingView: window focus {}", focused ? "gained" : "lost");

    if (!focused) {
        // HOME menu or console sleep: stop sending input and stop rendering
        // before the graphics service goes away underneath the session.
        MoonlightInputManager::instance().setControllerPollingActive(false);
        MoonlightInputManager::instance().dropInput();
    }

    session->set_suspended(!focused);
    streamclock::instance().windowFocus(focused, Settings::instance().sysclk_stream());
}

void StreamingView::draw(NVGcontext* vg, float x, float y, float width,
                         float height, Style style, FrameContext* ctx) {
    // Off screen, run nothing: no stream, input or overlays. This comes before
    // the termination check so a session dropped because the console turned
    // wifi off for sleep is not torn down while the compositor is stopped; the
    // check below picks it up on the first frame back.
    if (!windowFocused)
        return;

    if (session->is_terminated()) {
        reportTermination();
        return;
    }

    MoonlightInputManager::instance().setControllerPollingActive(
        !tempInputLock && session->is_active() && this->focused && !intro.covers());

    // The draw starts right after a screen refresh, which showed the last frame drawn.
    MoonlightSession::input_latency().refreshed(LiGetMicroseconds());

#ifdef __SWITCH__
    if (Settings::instance().frames_queue_size() <= 1)
        latchBeforeVsync();

    // A Native stream takes the screen's resolution at connect time, so a dock
    // change mid-stream can only take effect on the next connection.
    const int handheldMode = Settings::is_handheld() ? 1 : 0;
    if (lastHandheldMode != -1 && handheldMode != lastHandheldMode &&
        session->stream_choice().resolution == -1 &&
        (handheldMode == 1) != session->started_handheld()) {
        brls::Application::notify("streaming/profile_reconnect_hint"_i18n);
    }
    lastHandheldMode = handheldMode;
#endif

    session->draw(vg, (int) width, (int) height);
    if (!shown && session->has_shown()) {
        shown = true;
        intro.ready();
        const long long ms = (getCPUTimeUsec() - openedAt) / 1000;
        Logger::info("StreamingView: first frame {} ms after the press", ms);
        DebugMode::instance().event("first_frame", std::to_string(ms));
    }

    if (intro.covers()) {
        if (this->focused)
            handleIntro();
    } else if (!tempInputLock && session->is_active()) {
        handleInput();
    }
    handleOverlayCombo();
    handleMouseInputCombo();
    if (DebugMode::instance().on()) {
        postDebug();
        handleMarkCombo();
    }
    adaptBitrate();

    if (session->connection_status_is_poor()) {
        // moonlight-common-c reports "poor" for any late frame, including ones
        // late because the local decoder can't keep up. Tell them apart.
        auto decodeStats = session->session_stats()->video_decode_stats;
        const float frameBudgetMs =
            1000.0f / (float) std::max(session->stream_choice().fps, 1);
        const bool decoderOverloaded =
            decodeStats.current_decoding_time > frameBudgetMs * 0.9f ||
            (decodeStats.current_received_fps > 0 &&
             decodeStats.current_decoded_fps <
                 decodeStats.current_received_fps * 0.9f);
        const std::string warning =
            "\uE140 " + (decoderOverloaded ? "streaming/decoder_overloaded"_i18n
                                           : "streaming/bad_connection"_i18n);

        nvgFontSize(vg, 20);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

        nvgFontBlur(vg, 3);
        nvgFillColor(vg, nvgRGBA(0, 0, 0, 255));
        nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
        nvgText(vg, 50, height - 28, warning.c_str(), nullptr);

        nvgFontBlur(vg, 0);
        nvgFillColor(vg, nvgRGBA(255, 255, 255, 255));
        nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
        nvgText(vg, 50, height - 28, warning.c_str(), nullptr);
    }

    if (session->use_hdr() != m_use_hdr) {
        m_use_hdr = session->use_hdr();

    }

    if (Settings::instance().show_metrics())
        drawMetrics(vg, width);

    if (draw_stats) {
        // The stats only change a few times a second; formatting them and
        // laying the text out twice (blurred shadow + text) every frame cost
        // a noticeable part of the frame. Rebuild the text every 250 ms and
        // draw it once over a plain backdrop.
        nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
        nvgFontSize(vg, 20);
        nvgFontBlur(vg, 0);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BOTTOM);

        const auto statsNow = std::chrono::steady_clock::now();
        if (statsText.empty() ||
            statsNow - statsTextTime >= std::chrono::milliseconds(250)) {
            statsText = buildStatsText();
            statsTextTime = statsNow;
            nvgTextBoxBounds(vg, 20, 30, width, statsText.c_str(), nullptr,
                             statsBounds);
        }

        nvgBeginPath(vg);
        nvgRect(vg, statsBounds[0] - 6, statsBounds[1] - 4,
                statsBounds[2] - statsBounds[0] + 12,
                statsBounds[3] - statsBounds[1] + 8);
        nvgFillColor(vg, nvgRGBA(0, 0, 0, 170));
        nvgFill(vg);

        nvgFillColor(vg, nvgRGBA(0, 255, 0, 255));
        nvgTextBox(vg, 20, 30, width, statsText.c_str(), nullptr);
    }

    intro.draw(vg, getAlpha());
    Box::draw(vg, x, y, width, height, style, ctx);
}

// Glass-to-glass estimate: the host's capture and encode, half the round trip,
// then receive, decode, the frames waiting in the queue and rendering. `parts`
// gets {network, queue}.
float StreamingView::estimatedLatencyMs(float* parts) {
    auto stats = session->session_stats();
    uint32_t rtt = 0, rttVariance = 0;
    const bool hasRtt = LiGetEstimatedRttInfo(&rtt, &rttVariance);
    const auto& ds = stats->video_decode_stats;
    const auto& rs = stats->video_render_stats;
    const float networkMs = hasRtt ? rtt / 2.0f : 0.0f;
    const float queueMs =
        AVFrameHolder::instance().getFrameQueueSize() *
        (1000.0f / (float) std::max(session->stream_fps(), 1));
    if (parts) {
        parts[0] = networkMs;
        parts[1] = queueMs;
    }
    return ds.current_host_latency + networkMs + ds.current_receive_time +
           ds.current_decoding_time + queueMs + rs.rendering_time;
}

// The metrics chosen in Settings, refreshed four times a second.
void StreamingView::drawMetrics(NVGcontext* vg, float width) {
    const auto now = std::chrono::steady_clock::now();
    if (metricsTime == std::chrono::steady_clock::time_point{} ||
        now - metricsTime >= std::chrono::milliseconds(250)) {
        const auto& ds = session->session_stats()->video_decode_stats;
        // Shown frames over a whole second: a quarter is too few to count.
        const size_t shown = AVFrameHolder::instance().getShownFrameStat();
        const std::chrono::duration<float> elapsed = now - metricsFpsTime;
        if (elapsed.count() >= 1) {
            metricsShownFps = elapsed.count() < 2 ? (shown - metricsShown) / elapsed.count() : 0;
            metricsShown = shown;
            metricsFpsTime = now;
        }
        MetricsHud::Values values;
        // The decoder publishes its numbers only when frames come: none for
        // 2 s means none sent.
        values.pcFps = LiGetMillis() - ds.measurement_start_timestamp < 2500 ? ds.current_host_fps : 0;
        values.shownFps = metricsShownFps;
        values.latencyMs = estimatedLatencyMs();
        values.bitrateMbps = ds.current_bitrate_kbps / 1000.0f;
        values.lossPercent = ds.current_loss_percent;
        metricsItems = MetricsHud::items(values);
        metricsTime = now;
    }
    MetricsHud::draw(vg, 0, 0, width, getHeight(), metricsItems);
}

std::string StreamingView::buildStatsText() {
    auto stats = session->session_stats();

    const int videoFormat = session->video_format();
    const char* codecName =
        (videoFormat & VIDEO_FORMAT_MASK_AV1)    ? "AV1"
        : (videoFormat & VIDEO_FORMAT_MASK_H265) ? "HEVC"
        : (videoFormat & VIDEO_FORMAT_MASK_H264) ? "H.264"
                                                 : "?";
    auto statistics = fmt::format(
        "Stream: {}x{} @ {} FPS | {}{} | {:.1f} Mbps",
        session->stream_width(), session->stream_height(),
        session->stream_fps(), codecName,
        (videoFormat & VIDEO_FORMAT_MASK_10BIT) ? " 10-bit" : "",
        session->bitrate() / 1000.0f);
    statistics += "\n";

    uint32_t rtt = 0, rttVariance = 0;
    const bool hasRtt = LiGetEstimatedRttInfo(&rtt, &rttVariance);
    const auto& ds = stats->video_decode_stats;
    const auto& rs = stats->video_render_stats;
    float parts[2];
    const float totalMs = estimatedLatencyMs(parts);
    const float networkMs = parts[0], queueMs = parts[1];
    if (hasRtt) {
        statistics += fmt::format("Network RTT: {} ms (variance {} ms)\n",
                                  rtt, rttVariance);
    }
    statistics += fmt::format(
        "Latency estimate: {:.1f} ms (host {:.1f} + net {:.1f} + recv {:.1f} + decode {:.1f} + queue {:.1f} + render {:.1f})\n",
        totalMs, ds.current_host_latency, networkMs, ds.current_receive_time,
        ds.current_decoding_time, queueMs, rs.rendering_time);
    if (const auto& recent = session->input_latency_recent(); !recent.empty()) {
        // Measured with Solstice: a floor, the game's own reaction is not in it.
        const auto l = InputLatency::summarize(recent);
        statistics += fmt::format(
            "Command to screen (floor): {:.1f} ms, p95 {:.1f} (host wait {:.1f} + host send {:.1f} + net {:.1f} + "
            "decode {:.1f} + queue {:.1f} + display {:.1f}; waited for screen {:.1f}, p95 {:.1f})\n",
            l.total.median, l.total.p95, l.host_wait.median, l.host_send.median, l.network.median,
            l.decode.median, l.queue.median, l.display.median, l.slack.median, l.slack.p95);
    }
    if (ds.session_host_latency > 0) {
        statistics += fmt::format("Host capture and encode: {:.2f} | {:.2f} ms (peak {:.1f} ms)\n",
                                  ds.current_host_latency, ds.session_host_latency,
                                  ds.session_host_latency_max);
    }

    statistics += fmt::format(
                "Estimated host PC frame rate: {:.{}f} FPS\n"
                    "Incoming frame rate from network: {:.{}f} FPS\n"
                    "Decoding frame rate: {:.{}f} FPS\n"
                    "Rendering frame rate: {:.{}f} FPS\n",
                stats->video_decode_stats.current_host_fps, 2,
                stats->video_decode_stats.current_received_fps, 2,
                stats->video_decode_stats.current_decoded_fps, 2,
                stats->video_render_stats.rendered_fps, 2);

    statistics += fmt::format("Frames dropped by your network connection: {}\n"
                              "Average receive time: {:.{}f} | {:.{}f} ms\n"
                              "Average decode time: {:.{}f} | {:.{}f} ms\n"
                              "Average decoder delay: {:.{}f} | {:.{}f} ms\n"
                              "Average rendering time: {:.{}f} ms\n",
                              stats->video_decode_stats.network_dropped_frames,
                              stats->video_decode_stats.current_receive_time, 2,
                              stats->video_decode_stats.session_receive_time, 2,
                              stats->video_decode_stats.current_decoding_time, 2,
                              stats->video_decode_stats.session_decoding_time, 2,
                              stats->video_decode_stats.current_decoder_delay, 2,
                              stats->video_decode_stats.session_decoder_delay, 2,
                              stats->video_render_stats.rendering_time, 2);

    if (stats->video_render_stats.gpu_timed_frames > 0) {
        statistics += fmt::format("Average GPU render time: {:.{}f} ms\n",
                                  stats->video_render_stats.gpu_rendering_time, 2);
    }

    if (stats->video_render_stats.post_processed_frames > 0) {
        statistics += fmt::format(
            "Average post-processing pass time: {:.{}f} ms (D:{:.{}f} | U:{:.{}f} | S:{:.{}f})\n",
            /* "Post-processed frames: {} / {}\n", */
            stats->video_render_stats.post_processing_time, 2,
            stats->video_render_stats.dithering_time, 2,
            stats->video_render_stats.upscaling_time, 2,
            stats->video_render_stats.sharpening_time, 2
            /*stats->video_render_stats.post_processed_frames, */
            /*stats->video_render_stats.rendered_frames*/);
    }

#ifdef __SWITCH__
    statistics += fmt::format("Vsync latch delay | misses: {:.2f} ms | {}\n",
                              latchDelay.count() / 1e6, latchMissStat);
#endif
    statistics += fmt::format("Frames queue underflows | skipped: {} | {}\n"
                              "Queue empty | startup holds: {} | {}\n"
                              "Queue overflow | paced skips: {} | {}\n"
                              "Scheduled frame holds: {}\n"
                              "Frames presented by local clock: {}\n"
                              "Playout resyncs | estimated source: {} | {:.2f} FPS\n"
                              "Max pushes between draws: {}\n"
                              "Frames queue depth | target | capacity: {} | {} | {}",
                              AVFrameHolder::instance().getFakeFrameStat(),
                              AVFrameHolder::instance().getFrameDropStat(),
                              AVFrameHolder::instance().getFrameQueueEmptyStat(),
                              AVFrameHolder::instance().getFrameQueueRebufferHoldStat(),
                              AVFrameHolder::instance().getFrameQueueOverflowDropStat(),
                              AVFrameHolder::instance().getFrameQueuePacingSkipStat(),
                              AVFrameHolder::instance().getFrameQueueScheduledHoldStat(),
                              AVFrameHolder::instance().getFrameQueueLocalClockPacedFrameStat(),
                              AVFrameHolder::instance().getFrameQueuePlayoutResyncStat(),
                              AVFrameHolder::instance().getFrameQueueEstimatedSourceFps(),
                              AVFrameHolder::instance().getFrameQueueMaxPushBurstStat(),
                              AVFrameHolder::instance().getFrameQueueSize(),
                              AVFrameHolder::instance().getFrameQueueTargetDepth(),
                              AVFrameHolder::instance().getFrameQueueCapacity());
    return statistics;
}

void StreamingView::addKeyboard() {
    if (keyboard)
        return;

    keyboard = new KeyboardView(false);
    keyboardHolder->addView(keyboard);
}

void StreamingView::removeKeyboard() {
    if (!keyboard)
        return;

    keyboard->removeFromSuperView();
    keyboard = nullptr;
    Application::giveFocus(this);
}

void StreamingView::reportTermination() {
    if (terminationReported)
        return;
    terminationReported = true;

    if (session->termination_error() != ML_ERROR_NO_VIDEO_TRAFFIC) {
        terminate(false);
        return;
    }

    showError("error/no_video"_i18n, [this]() { terminate(false); });
}

void StreamingView::terminate(bool terminateApp) {
    if (terminated)
        return;
    terminated = true;
    savePlay(true);

    session->stop(terminateApp);
    streamclock::instance().end();

    int controllersCount = Application::getPlatform()->getInputManager()->getControllersConnectedCount();
    for (int i = 0; i < controllersCount; i++)
        Application::getPlatform()->getInputManager()->sendRumble(i, 0, 0);

    // Its menus first, however many are open, then the game.
    const std::vector<Activity*> stack = Application::getActivitiesStack();
    const auto own = std::find(stack.begin(), stack.end(), getParentActivity());
    popActivities(own == stack.end() ? 0 : stack.end() - own - 1, [this] { dismiss(); });
}

void StreamingView::handleInput() {
    if (!this->focused) {
        MoonlightInputManager::instance().dropInput();
        return;
    }

    if (keyboard) {
        static KeyboardState oldKeyboardState;
        KeyboardState keyboardState = keyboard->getKeyboardState();

        for (int i = 0; i < _VK_KEY_MAX; i++) {
            if (keyboardState.keys[i] != oldKeyboardState.keys[i]) {
                oldKeyboardState.keys[i] = keyboardState.keys[i];
                LiSendKeyboardEvent(
                    keyboard->getKeyCode((KeyboardKeys)i),
                    keyboardState.keys[i] ? KEY_ACTION_DOWN : KEY_ACTION_UP, 0);
            }
        }

        // Drop input if keyboard overlay presented
//        MoonlightInputManager::instance().dropInput();
    }
//    else {
    MoonlightInputManager::instance().handleInput(keyboard != nullptr);
//    }

    if (!Application::currentTouchState.empty()) {
        setBottomBarStatus("2");

        if (bottombarDelayTask != -1)
            cancelDelay(bottombarDelayTask);

        ASYNC_RETAIN
        bottombarDelayTask = delay(3000, [ASYNC_TOKEN]() {
            ASYNC_RELEASE
            setBottomBarStatus("1");
            bottombarDelayTask = -1;
        });
    }
}

#ifdef __SWITCH__
// Late latching: with double buffering the swapchain acquire in beginFrame()
// returns right after vsync, so draw() starts phase-locked to the display.
// Sleeping here lets frames decoded during the wait still make the next
// vsync. The wait adapts: a missed vsync (draw interval ~2 periods) backs it
// off and lowers a ceiling that only relaxes slowly, so probing rarely misses.
void StreamingView::latchBeforeVsync() {
    using namespace std::chrono;
    constexpr nanoseconds period(16666667);
    constexpr nanoseconds maxDelay = period - milliseconds(5);
    constexpr nanoseconds growStep = microseconds(50);
    constexpr nanoseconds ceilingRelaxStep = microseconds(5);

    const auto now = steady_clock::now();
    if (lastDrawStart.time_since_epoch().count() != 0) {
        const auto interval = now - lastDrawStart;
        if (interval > milliseconds(100)) {
            // Suspended or loading; not a deadline miss.
        } else if (interval > period * 3 / 2) {
            latchMissStat++;
            latchCeiling = std::max(nanoseconds::zero(), latchDelay - milliseconds(1));
            latchDelay = std::max(nanoseconds::zero(), latchDelay - milliseconds(2));
        } else {
            latchCeiling = std::min(latchCeiling + ceilingRelaxStep, maxDelay);
            latchDelay = std::min(latchDelay + growStep, latchCeiling);
        }
    }
    lastDrawStart = now;

    if (latchDelay > nanoseconds::zero())
        std::this_thread::sleep_for(latchDelay);
}
#endif

void StreamingView::handleOverlayCombo() {
    if (!this->focused)
        return;

    KeyComboOptions options = Settings::instance().overlay_options();

    static ControllerState controller;
    Application::getPlatform()->getInputManager()->updateUnifiedControllerState(
        &controller);

    static std::chrono::high_resolution_clock::time_point clock_counter;
    static bool buttonState = false;
    static bool used = false;

    auto duration = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::high_resolution_clock::now() - clock_counter);

    bool buttonsPressed = true;
    for (auto button : options.buttons) {
        buttonsPressed &= controller.buttons[button];
    }

    if (!buttonState && buttonsPressed) {
        buttonState = true;
        clock_counter = std::chrono::high_resolution_clock::now();
    } else if (buttonState && !buttonsPressed) {
        buttonState = false;
        used = false;
    } else if (buttonState && duration.count() >= options.holdTime && !used) {
        used = true;

        auto overlay = new IngameOverlay(this);
        Application::pushActivity(new Activity(overlay));
    }

#ifdef PLATFORM_SWITCH
    static bool oldSystemButtonOverlayPressed = false;
    bool systemButtonOverlayPressed = false;
    if (Settings::instance().get_overlay_system_button() == ButtonOverrideType::HOME)
        systemButtonOverlayPressed |= ((SwitchInputManager*) Application::getPlatform()->getInputManager())->isHomeButtonPressed();

    if (Settings::instance().get_overlay_system_button() == ButtonOverrideType::SCREENSHOT)
        systemButtonOverlayPressed |= ((SwitchInputManager*) Application::getPlatform()->getInputManager())->isScreenshotButtonPressed();

    if (oldSystemButtonOverlayPressed != systemButtonOverlayPressed) {
        oldSystemButtonOverlayPressed = systemButtonOverlayPressed;
        if (systemButtonOverlayPressed) {
            auto overlay = new IngameOverlay(this);
            Application::pushActivity(new Activity(overlay));
        }
    }
#endif
}

// Once a second, the loss and round trip for the bitrate adjustment.
void StreamingView::adaptBitrate() {
    const auto now = std::chrono::steady_clock::now();
    if (now - bitrateTime < std::chrono::seconds(1) || !session->is_active())
        return;
    bitrateTime = now;
    uint32_t rtt = 0, variance = 0;
    if (LiGetEstimatedRttInfo(&rtt, &variance))
        session->adapt_bitrate(session->session_stats()->video_decode_stats.current_loss_percent, rtt);
}

// What debug mode samples, twice a second from the stats the stream keeps.
void StreamingView::postDebug() {
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = now - debugTime;
    if (elapsed < std::chrono::milliseconds(500) || !session->is_active())
        return;
    debugTime = now;
    const auto& ds = session->session_stats()->video_decode_stats;
    const auto& rs = session->session_stats()->video_render_stats;
    DebugStreamState s;
    s.rx_fps = ds.current_received_fps;
    s.dec_fps = ds.current_decoded_fps;
    const size_t shown = AVFrameHolder::instance().getShownFrameStat();
    if (elapsed < std::chrono::seconds(2))
        s.shown_fps = (shown - debugShown) / std::chrono::duration<float>(elapsed).count();
    debugShown = shown;
    s.gap_ms = std::chrono::duration<float, std::milli>(AVFrameHolder::instance().takeLongestGap()).count();
    s.net_lost = ds.network_dropped_frames;
    s.queue_drop = AVFrameHolder::instance().getFrameDropStat();
    s.idr = MoonlightSession::keyframe_requests();
    s.kbps_ask = session->bitrate();
    s.kbps_real = ds.current_bitrate_kbps;
    s.w = session->stream_width();
    s.h = session->stream_height();
    s.fps = session->stream_fps();
    const int format = session->video_format();
    s.codec = (format & VIDEO_FORMAT_MASK_AV1)    ? "AV1"
              : (format & VIDEO_FORMAT_MASK_H265) ? "HEVC"
                                                  : "H.264";
    s.loss_pct = ds.current_loss_percent;
    uint32_t rtt = 0, variance = 0;
    if (LiGetEstimatedRttInfo(&rtt, &variance)) {
        s.rtt_ms = rtt;
        s.rtt_var_ms = variance;
    }
    s.host_ms = ds.current_host_latency;
    s.host_ms_max = ds.current_host_latency_max;
    s.recv_ms = ds.current_receive_time;
    s.dec_ms = ds.current_decoding_time;
    float parts[2];
    s.total_ms = estimatedLatencyMs(parts);
    s.queue_ms = parts[1];
    if (const auto waits = AVFrameHolder::instance().takeWaits()) {
        s.wait_ms_avg = waits->avg;
        s.wait_ms_p95 = waits->p95;
    }
    if (AVFrameHolder::instance().getFrameQueueTargetDepth() == 0)
        s.hold_late = Settings::instance().hold_late_frame();
    s.render_ms = rs.rendering_time;
    s.poor = session->connection_status_is_poor();
    if (const auto& recent = session->input_latency_recent(); !recent.empty()) {
        const auto sum = InputLatency::summarize(
            {recent.end() - std::min<size_t>(recent.size(), 10), recent.end()});
        s.cmd_ms = sum.total.median;
        s.slack_ms = sum.slack.median;
    }
    DebugMode::instance().post(s);
}

// Both sticks pressed in for a second: "marked by the user" in the debug log.
// The overlay menu uses other buttons, and games rarely hold both.
void StreamingView::handleMarkCombo() {
    if (!this->focused)
        return;
    static ControllerState controller;
    Application::getPlatform()->getInputManager()->updateUnifiedControllerState(&controller);
    static std::chrono::steady_clock::time_point since;
    static bool held = false, used = false;
    const bool pressed = controller.buttons[BUTTON_LSB] && controller.buttons[BUTTON_RSB];
    if (pressed && !held) {
        held = true;
        used = false;
        since = std::chrono::steady_clock::now();
    } else if (!pressed) {
        held = false;
    } else if (!used && std::chrono::steady_clock::now() - since >= std::chrono::seconds(1)) {
        used = true;
        DebugMode::instance().mark();
    }
}

void StreamingView::handleMouseInputCombo() {
    if (!this->focused)
        return;

    KeyComboOptions options = Settings::instance().mouse_input_options();
    if (options.buttons.empty())
        return;

    static ControllerState controller;
    Application::getPlatform()->getInputManager()->updateUnifiedControllerState(
        &controller);

    static std::chrono::high_resolution_clock::time_point clock_counter;
    static bool buttonState = false;
    static bool used = false;

    auto duration = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::high_resolution_clock::now() - clock_counter);

    bool buttonsPressed = true;
    for (auto button : options.buttons) {
        buttonsPressed &= controller.buttons[button];
    }

    if (!buttonState && buttonsPressed) {
        buttonState = true;
        clock_counter = std::chrono::high_resolution_clock::now();
    } else if (buttonState && !buttonsPressed) {
        buttonState = false;
        used = false;
    } else if (buttonState && duration.count() >= options.holdTime && !used) {
        used = true;

        auto overlay = new StreamingInputOverlay(this);
        Application::pushActivity(new Activity(overlay));
    }
}

void StreamingView::onLayout() {
    Box::onLayout();
    if (keyboardHolder) {
        keyboardHolder->setWidth(getWidth());
        keyboardHolder->setHeight(getHeight());
    }
}

StreamingView::~StreamingView() {
    
    MoonlightInputManager::instance().stopControllerPolling();
    Application::getPlatform()->disableScreenDimming(false);
    Application::getWindowFocusChangedEvent()->unsubscribe(
        windowFocusSubscription);
    Application::getPlatform()
        ->getInputManager()
        ->getKeyboardKeyStateChanged()
        ->unsubscribe(keysSubscription);
    terminated = true;
    savePlay(true);
    session->stop(false);
    MoonlightSession::release(session);
    streamclock::instance().end();
}
