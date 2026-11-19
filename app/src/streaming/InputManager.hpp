//
//  InputManager.hpp
//  Moonlight
//
//  Created by Даниил Виноградов on 27.05.2021.
//

#pragma once

#include "Singleton.hpp"
#include "keyboard_view.hpp"
#include <borealis.hpp>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

// Moonlight ready gamepad
struct GamepadState {
    short buttonFlags = 0;
    unsigned char leftTrigger = 0;
    unsigned char rightTrigger = 0;
    short leftStickX = 0;
    short leftStickY = 0;
    short rightStickX = 0;
    short rightStickY = 0;

    bool is_equal(GamepadState other) {
        return buttonFlags == other.buttonFlags &&
               leftTrigger == other.leftTrigger &&
               rightTrigger == other.rightTrigger &&
               leftStickX == other.leftStickX &&
               leftStickY == other.leftStickY &&
               rightStickX == other.rightStickX &&
               rightStickY == other.rightStickY;
    }
};

struct MouseStateS {
    float scroll_y = 0;
    bool l_pressed = 0;
    bool m_pressed = 0;
    bool r_pressed = 0;
};

struct RumbleValues {
    unsigned short lowFreqMotor;
    unsigned short highFreqMotor;
    uint16_t leftTriggerMotor;
    uint16_t rightTriggerMotor;
};

class MoonlightInputManager : public Singleton<MoonlightInputManager> {
  public:
    MoonlightInputManager();
    void dropInput();
    void handleInput(bool ignoreTouch = false);
    void handleRumble(unsigned short controller, unsigned short lowFreqMotor, unsigned short highFreqMotor);
    void handleRumbleTriggers(unsigned short controller, unsigned short lowFreqMotor, unsigned short highFreqMotor);
    void updateTouchScreenPanDelta(brls::PanGestureStatus panStatus);
    void reloadButtonMappingLayout();
    static uint8_t controllerType();
    void setInputEnabled(bool enabled);

    // Gamepads are polled on a dedicated thread while streaming so a button
    // press is sent within a few ms instead of waiting for the next UI frame.
    void startControllerPolling();
    void stopControllerPolling();
    void setControllerPollingActive(bool active) {
        // A (re)connected host has no controllers yet: announce them again.
        if (active && !pollActive)
            announcedControllerCount = -1;
        pollActive = active;
    }
    static void leftMouseClick();
    static void rightMouseClick();

    // Since the stream started, for the session log and debug mode: polls that
    // read the controllers, the time between them and the time spent reading
    // and sending, in microseconds.
    struct PollStats {
        std::atomic<uint64_t> polls{0}, interval_us{0}, work_us{0};
        // The longest gap since a reader last took it with exchange(0).
        mutable std::atomic<uint64_t> max_interval_us{0};
    };
    const PollStats& pollStats() const { return polls; }

  private:
    enum class DesktopScrollAxis {
        None,
        Horizontal,
        Vertical,
    };

    RumbleValues rumbleCache[GAMEPADS_MAX];
    GamepadState lastGamepadStates[GAMEPADS_MAX];
    uint32_t heldWhileDisabled[GAMEPADS_MAX] = {};
    brls::ControllerButton mappingButtons[brls::_BUTTON_MAX];
    std::optional<brls::PanGestureStatus> panStatus;
    std::map<uint32_t, bool> activeTouchIDs;
    brls::Point desktopMouseRemainder = {0, 0};
    brls::Point desktopScrollRemainder = {0, 0};
    float pendingHorizontalScroll = 0;
    unsigned pendingHorizontalScrollEvents = 0;
    DesktopScrollAxis desktopScrollAxis = DesktopScrollAxis::None;
    std::chrono::steady_clock::time_point lastDesktopScrollEvent;
    bool inputDropped = false;
    std::atomic<bool> inputEnabled = true;

    std::thread pollThread;
    std::atomic<bool> pollRunning = false;
    std::atomic<bool> pollActive = false;
    // Controllers announced to the host with LiSendControllerArrivalEvent;
    // -1 forces a new announcement (new stream or reconnect).
    std::atomic<int> announcedControllerCount = -1;
    std::atomic<bool> pollSpecialKey = false;
    std::mutex controllersMutex;
    PollStats polls;

    brls::ControllerState mapController(brls::ControllerState controller);
    static short glfwKeyToVKKey(brls::BrlsKeyboardScancode key);
    void sendRelativeMouseMove(brls::Point offset);
    void handleDesktopMouseScroll(brls::Point scroll);
    void sendDesktopMouseScroll(brls::Point scroll);

    GamepadState getControllerState(int controllerNum, bool specialKey);
    void holdBackHeldWhileDisabled(int controllerNum, brls::ControllerState& controller);
    void handleControllers(bool specialKey, bool fromPollThread = false);
    void controllerPollLoop();

    static short controllersToMap();
};
