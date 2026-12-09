#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Command-to-screen delay from Solstice's input latency marks (moonlight-common-c
// LI_FF_INPUT_LATENCY_MARKS): from a gamepad command leaving the Switch to the
// first frame the host captured after receiving it being on screen. A floor of
// the button-to-screen delay: the time the game takes to react is not in it.
//
// All times are LiGetMicroseconds(). received/decoded run on the decoder
// thread, picked/refreshed on the render thread, report on the control thread.
class InputLatency {
  public:
    // One measured command, in ms. The stages add up to `total`.
    struct Sample {
        float total = 0;      // command sent -> frame on screen
        float host_wait = 0;  // command on the host -> the game presented a frame
        float host_send = 0;  // that present -> its last packet sent
        float network = 0;    // the network both ways and the frame's reassembly
        float decode = 0;     // reassembled -> decoded
        float queue = 0;      // decoded -> picked for the screen
        float display = 0;    // picked -> the screen refresh that showed it
        uint64_t shown_us = 0;

        // How long the decoded frame waited for the screen.
        float slack() const { return queue + display; }
    };

    // Mean, median and p95 of one stage, in ms.
    struct Stage {
        float mean = 0, median = 0, p95 = 0;
    };

    // Per stage, in the order of Sample; `count` samples.
    struct Summary {
        size_t count = 0;
        Stage total, host_wait, host_send, network, decode, queue, display, slack;
    };

    void reset();

    void received(uint32_t frame, uint64_t us);
    void decoded(uint32_t frame, uint64_t us);
    // The frame drawn now; it is on screen at the next refreshed().
    void picked(uint32_t frame, uint64_t us);
    // The screen just refreshed: on the Switch, the draw starts right after it.
    void refreshed(uint64_t us);
    void report(uint32_t frame, uint64_t sentUs, uint32_t hostWaitUs, uint32_t hostSendUs);

    // Samples completed since the last call.
    std::vector<Sample> take();

    static Summary summarize(const std::vector<Sample>& samples);

  private:
    struct Stamps {
        uint32_t frame = UINT32_MAX;
        uint64_t received = 0, decoded = 0, picked = 0, shown = 0;
    };
    struct Pending {
        uint32_t frame;
        uint64_t sent;
        uint32_t wait, send;
    };

    static constexpr size_t kFrames = 256;
    // A report waits this many frames at most for one of them to be shown.
    static constexpr uint32_t kShownWithin = 32;
    static constexpr size_t kMaxPending = 16;

    Stamps& stampsLocked(uint32_t frame);
    void completeLocked();

    std::mutex mutex;
    std::array<Stamps, kFrames> frames;
    bool hasPicked = false;
    uint32_t lastPicked = 0;
    std::vector<Pending> pending;
    std::vector<Sample> done;
};

// "total=12.3/11.8/15.0 wait=..." : mean/median/p95 per stage, for the session log.
std::string formatInputLatency(const InputLatency::Summary& s);
