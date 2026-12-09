#pragma once

#include "Singleton.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The stream as the UI thread last saw it. Counters grow during a connection.
struct DebugStreamState {
    float rx_fps = 0, dec_fps = 0;
    std::optional<float> shown_fps;  // none when the last sample is too old to tell
    float gap_ms = 0;  // the longest wait for a new frame since the last sample
    uint64_t net_lost = 0, queue_drop = 0, idr = 0;
    int kbps_ask = 0;
    float kbps_real = 0;
    int w = 0, h = 0, fps = 0;
    std::string codec;
    float loss_pct = 0;
    std::optional<uint32_t> rtt_ms, rtt_var_ms;
    float host_ms = 0, host_ms_max = 0;
    float recv_ms = 0, dec_ms = 0, queue_ms = 0, render_ms = 0, total_ms = 0;
    // From the decoder to the screen, frames shown since the last sample.
    std::optional<float> wait_ms_avg, wait_ms_p95;
    bool poor = false;
    std::optional<bool> hold_late;  // lowest latency only
    // Median of the last command-to-screen marks and of their wait for the screen (Solstice only).
    std::optional<float> cmd_ms, slack_ms;
};

// Debug mode (Settings > Debug): a sample a second on a low-priority thread,
// written to the card, and sent from another one to the Solstice host of the
// stream. See docs/debug-mode.md.
class DebugMode : public Singleton<DebugMode> {
  public:
    // At start and when the setting changes. UI thread.
    void apply(bool on);
    bool on() const { return running; }
    // Ends the threads before the app exits; the runners keep logging.
    void shutdown();

    // A stream to this host starts or ends: each gets its own session. UI thread.
    void streamStarted(const std::string& address, unsigned short httpsPort,
                       const std::string& hostVersion, const std::string& videoJson);
    void streamEnded(const std::string& why);
    // Copies the state for the next sample. UI thread.
    void post(const DebugStreamState& state);
    // Any thread.
    void event(std::string_view name, std::string_view message = {});
    // Marked by the user, with a notice on screen. UI thread.
    void mark();

    ~DebugMode();

  private:
    struct Host {
        std::string address, version, video;
        unsigned short httpsPort = 0;
    };
    // A card file the host of a stream should get.
    struct Outgoing {
        std::string id, path;
        Host host;
        uint64_t sent = 0;
    };

    void stopThreads();
    void sampleLoop();
    void sendLoop();
    std::string sample(int64_t nowMs);
    std::string openSession(const std::optional<Host>& host);

    std::thread sampler, sender;
    std::atomic<bool> running{false};
    std::mutex lock;
    std::condition_variable wake;
    bool stopping = false;

    // Shared, under `lock`.
    std::vector<std::string> events;
    std::optional<DebugStreamState> stream;
    std::optional<Host> target;
    uint64_t targetChanges = 0;
    std::string current;             // the session being written
    std::vector<Outgoing> outgoing;  // what the sender works on

    std::atomic<uint64_t> senderUs{0}, queuedBytes{0};
    std::atomic<bool> cancelSend{false};  // aborts a request under way

    // The sampler's own, between two samples.
    std::optional<DebugStreamState> lastStream;
    std::optional<bool> lastDocked;
    uint64_t lastPolls = 0, lastPollUs = 0, lastWorkUs = 0;
    std::vector<uint64_t> lastIdle, lastTicks;
};
