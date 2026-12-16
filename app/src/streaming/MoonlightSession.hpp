#pragma once

#include "BitrateAdapter.hpp"
#include "GameStreamClient.hpp"
#include "InputLatency.hpp"
#include "MoonlightSessionDecoderAndRenderProvider.hpp"
#include "StreamCapacity.hpp"
#include <nanovg.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

struct SessionStats {
    VideoDecodeStats video_decode_stats;
    VideoRenderStats video_render_stats;
};

struct DownloadHold;

class MoonlightSession {
  public:
    static void
    set_provider(MoonlightSessionDecoderAndRenderProvider* provider);

    MoonlightSession(const std::string& address, int app_id);
    ~MoonlightSession();

    static MoonlightSession* activeSession();
    // Deletes the session, or, while a start runs on its behalf, ends that
    // start and lets its last callback delete it. Never waits.
    static void release(MoonlightSession* session);

    // Command-to-screen marks of the stream (Solstice only), any thread.
    static InputLatency& input_latency();
    // The last measured commands, newest last. UI thread.
    const std::vector<InputLatency::Sample>& input_latency_recent() const { return m_latency_recent; }

    void start(ServerCallback<bool> callback, bool is_sunshine);
    void stop(int terminate_app);
    // Gives up a start in progress: its callback gets a failure as soon as it
    // can, and nothing more is opened on the PC.
    void interrupt();
    void set_address(const std::string& address) { m_address = address; }

    // Stream with these parameters instead of the Settings profile (used by
    // the connection capacity test). Applies to the next start(). Such a
    // session does not reconnect on its own: a drop ends it (is_terminated).
    void set_config_override(const StageConfig& config) {
        m_config_override = config;
    }

    void restart(bool from_display = false);

    void draw(NVGcontext* vg, int width, int height);

    // Draw the video into this rectangle of the window, in pixels, instead
    // of the whole window. A zero size goes back to the whole window.
    void set_video_rect(int x, int y, int w, int h) {
        m_video_rect[0] = x;
        m_video_rect[1] = y;
        m_video_rect[2] = w;
        m_video_rect[3] = h;
    }

    // Stop touching the GPU while the app is off screen, and drop renderer
    // state that may not survive a console sleep once it is back.
    void set_suspended(bool suspended);
    bool is_suspended() const { return m_suspended; }

    bool is_active() const { return m_is_active; }
    bool is_terminated() const { return m_is_terminated; }
    // A frame of the game has been drawn.
    bool has_shown() const { return m_has_shown; }
    // The PC opened or resumed the game in the last start().
    bool launched() const { return m_launched; }
    int termination_error() const { return m_termination_error; }

    bool connection_status_is_poor() const {
        return m_connection_status_is_poor;
    }

    bool use_hdr() const {
        return m_use_hdr;
    }

    // Negotiated stream parameters (valid once the video decoder is set up).
    int video_format() const;
    int stream_width() const;
    int stream_height() const;
    int stream_fps() const;
    // What the host encodes at: the chosen bitrate, or what the network allows
    // when the PC adjusts it.
    int bitrate() const { return m_bitrate ? m_bitrate->kbps() : m_config.bitrate; }
    // One second of the stream, for the bitrate adjustment. UI thread.
    void adapt_bitrate(double lossPct, uint32_t rttMs) {
        if (m_bitrate)
            m_bitrate->second(lossPct, rttMs);
    }
    // The resolution, FPS and bitrate this PC streams with (its own or the
    // global ones), as of the last start().
    const StreamChoice& stream_choice() const { return m_choice; }

    // Keyframes asked of the host during this connection.
    static uint32_t keyframe_requests();

    SessionStats* session_stats() const {
        return (SessionStats*)&m_session_stats;
    }

    // Audio counters of this connection, zero without an audio renderer. The
    // audio thread writes them without a lock: a read may be slightly stale.
    AudioJitterStats audio_stats() const;

  private:
    void release_downloads();
    std::string debug_video() const;
    bool adapts_bitrate() const;
    // Adds the connection that is ending to stream.log, once. UI thread, before
    // LiStopConnection clears the counters.
    void log_stream(const std::string& end);

    static void connection_stage_starting(int);
    static void connection_stage_complete(int);
    static void connection_stage_failed(int, int);
    static void connection_started();
    static void connection_terminated(int);
    void handle_connection_terminated(int error_code);
    void follow_display_size();
    static void connection_log_message(const char* format, ...);
    static void connection_rumble(unsigned short, unsigned short,
                                  unsigned short);
    static void connection_rumble_triggers(uint16_t controllerNumber,
                                           uint16_t leftTriggerMotor, uint16_t rightTriggerMotor);
    static void connection_status_update(int);
    static void connection_set_hdr_mode(bool);
    static void connection_input_latency_report(uint32_t frameNumber, uint64_t markSentUs,
                                                uint32_t hostWaitUs, uint32_t hostSendUs);
    void collect_input_latency();

    static int video_decoder_setup(int, int, int, int, void*, int);
    static void video_decoder_start();
    static void video_decoder_stop();
    static void video_decoder_cleanup();
    static int video_decoder_submit_decode_unit(PDECODE_UNIT);

    static int audio_renderer_init(int, const POPUS_MULTISTREAM_CONFIGURATION,
                                   void*, int);
    static void audio_renderer_start();
    static void audio_renderer_stop();
    static void audio_renderer_cleanup();
    static void audio_renderer_decode_and_play_sample(char*, int);

    std::string m_address;
    int m_app_id;
    bool m_is_sunshine = false;
    STREAM_CONFIGURATION m_config;
    CONNECTION_LISTENER_CALLBACKS m_connection_callbacks;
    DECODER_RENDERER_CALLBACKS m_video_callbacks;
    AUDIO_RENDERER_CALLBACKS m_audio_callbacks;

    IFFmpegVideoDecoder* m_video_decoder = nullptr;
    IVideoRenderer* m_video_renderer = nullptr;
    int m_video_rect[4] = {0, 0, 0, 0};
    IAudioRenderer* m_audio_renderer = nullptr;

    bool m_is_active = false;
    bool m_is_terminated = false;
    bool m_stop_requested = false;
    std::atomic<bool> m_interrupted{false};
    // Callbacks of a start still to come back on the UI thread; they use the
    // session, so it lives until the last one.
    int m_pending = 0;
    bool m_released = false;
    bool m_restart_due = false;  // the decoder asked while a start ran
    // One callback came back: true when the session was released and the
    // callback must not go on (the session may be deleted).
    bool settle();
    bool m_has_shown = false;
    bool m_launched = false;
    std::shared_ptr<DownloadHold> m_download_hold;
    std::unique_ptr<BitrateAdapter> m_bitrate;
    uint64_t m_generation = 0;
    int m_termination_error = 0;
    bool m_connection_status_is_poor = false;
    bool m_suspended = false;
    bool m_invalidate_renderer_pending = false;
    bool m_use_hdr = false;
    bool m_started_handheld = false;
    StreamChoice m_choice;
    std::optional<StageConfig> m_config_override;

    SessionStats m_session_stats = {};
    uint64_t m_last_stats_update_ms = 0;
    std::atomic<bool> m_log_due{false};  // connected and not in stream.log yet
    uint32_t m_rtt_ms = 0, m_rtt_max_ms = 0;
    std::vector<InputLatency::Sample> m_latency_recent;   // the last 50
    std::vector<InputLatency::Sample> m_latency_session;  // for stream.log
    std::mutex m_latency_session_lock;  // log_stream also runs on the connection thread
    bool m_debug_started = false;  // debug mode has a session for this stream
    std::string m_debug_end = "stopped";
    uint64_t m_display_size_changed_ms = 0;  // when the native size last changed
};
