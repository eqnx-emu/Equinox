#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// The start the renderer runs. A marker file on the SD card picks one, so the
// same build can be compared with itself.
enum class AudioMode {
    Legacy,       // as origin/master: start on the first packet, no fade, no pump
    FadeOnly,     // the default: no reserve, the crossfade and the fade-in, audren pumped
    FadeReserve,  // FadeOnly, and a 10 ms reserve before start and after a dry queue
};

// Counters for one stream, written to stream.log.
struct AudioJitterStats {
    AudioMode mode = AudioMode::FadeReserve;
    uint32_t packets = 0;      // packets that reached the renderer
    uint32_t underruns = 0;    // silence after playback started, one per episode
    uint32_t dropped = 0;      // packets thrown away by the limits
    uint32_t concealed = 0;    // packets the stream lost, decoded with concealment
    int minQueuedMs = -1;      // lowest queue after playback started, -1 before that
    uint32_t queuedCount = 0;  // packets that gave a queue level after playback started
    uint64_t queuedSumMs = 0;  // for the average
    // Packets that found nothing queued after playback started. An upper bound on
    // the silent cuts, not their exact count: a cut counts once for each packet
    // that finds the queue empty, and a packet that arrives on the very end of the
    // audio counts although nothing was missing.
    uint32_t emptyArrivals = 0;
    // Longest time between two packets as they reach the decode thread
    // (moonlight's AudioDec), not as they arrive from the network. A gap here
    // can come from the decode thread running late, so it does not show Wi-Fi
    // loss. -1 before two packets.
    int maxGapMs = -1;
    uint32_t gapsOver20 = 0;   // gaps longer than GAP_ALERT_MS, same clock as maxGapMs
};

// 1.5 ms at 48 kHz: the length of the crossfade and of the fade-in.
constexpr size_t FADE_FRAMES = 72;

// Decides what the audio renderer does with each packet. It has no libnx in it,
// so the rules run on the PC tests.
class AudioJitter {
  public:
    // Held before playback starts, and again after the queue runs dry.
    static constexpr int RESERVE_MS = 10;
    // Waiting in moonlight-common-c. Same as origin/master.
    static constexpr int MAX_PENDING_MS = 30;
    // Waiting in audren: 40 ms in every mode, as origin/master. A higher ceiling
    // leaves the queue 10 ms deeper after one spike, until the next pause. Raise it
    // only if the console's gap_max shows that it is needed.
    static constexpr int MAX_QUEUED_MS = 40;
    static constexpr int MAX_QUEUED_PUMP_MS = 40;
    // A gap between audio packets longer than this is counted in the stats.
    static constexpr int GAP_ALERT_MS = 20;

    struct Config {
        AudioMode mode;
        int reserveMs;         // 0 never pauses the voice
        bool fade;             // crossfade after a drop, fade-in after a dry queue
        bool pump;             // audrvUpdate runs on its own thread every 5 ms
        int queueCeilingMs;    // a packet is dropped when audren holds more than this
    };
    static Config configFor(AudioMode mode);

    struct Packet {
        int pendingMs;   // waiting in moonlight-common-c
        int queuedMs;    // handed to audren and not played yet, before this packet
        bool slotFree;   // a wave buffer is free for it
        int packetMs;
        bool concealed;  // the stream lost it, so it was decoded with concealment
        int64_t nowMs;   // monotonic clock when the packet arrived
    };

    struct Decision {
        bool drop;       // do not hand it to audren
        bool play;       // the voice runs after this packet; false keeps it paused
        bool saveStart;  // dropped: keep its first FADE_FRAMES for the next crossfade
        bool crossfade;  // blend this packet in from the saved start
        bool fadeIn;     // ramp this packet up from silence after a dry queue
    };

    explicit AudioJitter(Config config = configFor(AudioMode::FadeReserve));

    Decision onPacket(const Packet& packet);
    void reset();
    const AudioJitterStats& stats() const { return m_stats; }
    const Config& config() const { return m_config; }

  private:
    Config m_config;
    AudioJitterStats m_stats;
    bool m_playing = false;
    bool m_started = false;          // a packet has played, so silence after it is an underrun
    bool m_dry = false;              // an underrun episode is open; it closes when a packet plays
    bool m_dropPending = false;      // a drop happened since the last packet kept
    bool m_underrunPending = false;  // the queue ran dry since the last packet kept
    // When the audio handed to audren stops playing, from the arrival clock. -1 while paused.
    int64_t m_playEndMs = -1;
    int64_t m_lastArrivalMs = -1;    // arrival of the previous packet, -1 before the first
};

// Ramps the first `rampFrames` frames up from silence.
void applyFadeIn(int16_t* samples, size_t frames, int channels, size_t rampFrames);

// Empty when no packet arrived, so the stream.log line stays as it was.
std::string formatAudioJitter(const AudioJitterStats& stats);
