#include "MoonlightSession.hpp"
#include "AVFrameHolder.hpp"
#include <atomic>
#include "GameStreamClient.hpp"
#include "InputManager.hpp"
#include "DebugLog.hpp"
#include "DebugMode.hpp"
#include "Settings.hpp"
#include "StreamCapacity.hpp"
#include "AudioJitter.hpp"
#include "StreamLog.hpp"
#include "borealis.hpp"
#include "download_service.hpp"
#include "transfers.hpp"
#include "emu/DataRoot.hpp"
#include <algorithm>
#include <ctime>
#include <functional>
#include <mutex>
#include <string.h>
#include <utility>
#include <vector>


using namespace brls;

int m_video_format;
static int m_stream_width = 0;
static int m_stream_height = 0;
static int m_stream_fps = 0;
static MoonlightSession* m_active_session = nullptr;
// Workers inside LiStartConnection (one at most, moonlight-common-c is global)
// and the starts that wait for it to come out. UI thread only.
static int s_connecting = 0;
static std::vector<std::function<void()>> s_waiting_starts;
static uint64_t m_session_generation = 0;
static MoonlightSessionDecoderAndRenderProvider* m_provider = nullptr;
static StreamEvents s_stream_events;


int MoonlightSession::video_format() const { return m_video_format; }
int MoonlightSession::stream_width() const { return m_stream_width; }
int MoonlightSession::stream_height() const { return m_stream_height; }
int MoonlightSession::stream_fps() const { return m_stream_fps; }

// One transfers::suspend, and the one resumeAll that undoes it. Shared
// with the suspend callback, which can outlive the session: it runs later on
// the UI thread, after the user may have stopped the stream or deleted the
// session. UI thread only.
struct DownloadHold {
    bool held = false;   // a suspend is in force and not yet resumed
    bool ended = false;  // the session is done with it: do not connect

    void release() {
        ended = true;
        if (!held) return;
        held = false;
        transfers::resumeAll();
    }
};

void MoonlightSession::release_downloads() {
    if (m_download_hold) m_download_hold->release();
}

uint32_t MoonlightSession::keyframe_requests() { return s_stream_events.idr_requests; }

void MoonlightSession::log_stream(const std::string& end) {
    m_debug_end = end;
    if (!m_log_due.exchange(false) || m_config_override || !m_video_decoder)
        return;

    const VideoDecodeStats ds = *m_video_decoder->video_decode_stats();
    StreamSummary s;
    const std::time_t now = std::time(nullptr);
    char date[32] = "";
    if (const std::tm* local = std::localtime(&now))
        std::strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", local);
    s.date = date;
    s.version = APP_VERSION;
    s.codec = (m_video_format & VIDEO_FORMAT_MASK_AV1)    ? "AV1"
              : (m_video_format & VIDEO_FORMAT_MASK_H265) ? "HEVC"
                                                          : "H.264";
    s.end = end;
    s.handheld = Settings::is_handheld();
    s.width = m_stream_width;
    s.height = m_stream_height;
    s.fps = m_stream_fps;
    s.seconds = ds.session_ms / 1000;
    s.asked_kbps = m_config.bitrate;
    s.average_kbps = ds.session_ms ? ds.session_received_bytes * 8.0f / ds.session_ms : 0;
    s.peak_kbps = ds.session_peak_bitrate_kbps;
    s.received_frames = ds.total_received_frames + ds.current_received_frames;
    s.lost_frames = ds.network_dropped_frames;
    s.idr_requests = s_stream_events.idr_requests;
    s.rfi_requests = s_stream_events.rfi_requests;
    s.rfi_recoveries = s_stream_events.rfi_recoveries;
    s.decoder_overflows = s_stream_events.decoder_overflows;
    s.dropped_frames = AVFrameHolder::instance().getFrameDropStat();
    const uint32_t decoded = ds.total_decoded_frames + ds.current_decoded_frames;
    s.decode_ms = decoded ? (ds.total_decode_time + ds.current_decode_time) / 1000.0f / decoded : 0;
    s.host_ms = ds.session_host_latency;
    s.host_max_ms = ds.session_host_latency_max;
    const auto& polls = MoonlightInputManager::instance().pollStats();
    s.poll_ms = polls.polls ? polls.interval_us / 1000.0f / polls.polls : 0;
    s.decoder_mhz = ds.session_decoder_mhz;
    s.decoder_top_percent = ds.session_decoder_top_percent;
    s.rtt_ms = m_rtt_ms;
    s.rtt_max_ms = m_rtt_max_ms;
    {
        std::lock_guard<std::mutex> guard(m_latency_session_lock);
        if (!m_latency_session.empty())
            s.input_latency = formatInputLatency(InputLatency::summarize(m_latency_session));
    }
    s.upscaling = m_session_stats.video_render_stats.upscaled_frames > 0;
    s.receive_buffer = s_stream_events.receive_buffer;
    if (m_audio_renderer)
        s.audio = formatAudioJitter(m_audio_renderer->jitter_stats());

    brls::async([line = formatStreamSummary(s)] {
        static std::mutex fileLock;
        std::lock_guard<std::mutex> guard(fileLock);
        if (!appendCapped(std::string(emu::kDataRoot) + "/stream.log", line, 128 * 1024))
            brls::Logger::warning("MoonlightSession: could not write stream.log");
    });
}

InputLatency& MoonlightSession::input_latency() {
    static InputLatency latency;
    return latency;
}

void MoonlightSession::connection_input_latency_report(uint32_t frameNumber, uint64_t markSentUs,
                                                       uint32_t hostWaitUs, uint32_t hostSendUs) {
    input_latency().report(frameNumber, markSentUs, hostWaitUs, hostSendUs);
}

// Moves the measured commands to the overlay window, the session total and
// the debug log, one event per command so the slack can be followed in time.
void MoonlightSession::collect_input_latency() {
    constexpr size_t kRecent = 50, kSession = 36000;
    for (const InputLatency::Sample& s : input_latency().take()) {
        if (m_latency_recent.size() >= kRecent)
            m_latency_recent.erase(m_latency_recent.begin());
        m_latency_recent.push_back(s);
        {
            std::lock_guard<std::mutex> guard(m_latency_session_lock);
            if (m_latency_session.size() < kSession)
                m_latency_session.push_back(s);
        }
        char text[160];
        std::snprintf(text, sizeof text,
                      "total=%.2f host_wait=%.2f host_send=%.2f network=%.2f decode=%.2f queue=%.2f display=%.2f",
                      s.total, s.host_wait, s.host_send, s.network, s.decode, s.queue, s.display);
        DebugMode::instance().event("cmd_to_screen", text);
    }
}

// Sessions alive. The UI sounds hold audren, which a stream renders its
// audio through: they come back when the last session is deleted, and a
// released session lives until its start is out of LiStartConnection.
static int s_sessions = 0;

MoonlightSession* MoonlightSession::activeSession() {
    return m_active_session;
}

void MoonlightSession::set_provider(
    MoonlightSessionDecoderAndRenderProvider* provider) {
    m_provider = provider;
}

MoonlightSession::MoonlightSession(const std::string& address, int app_id) {
    m_address = address;
    m_app_id = app_id;
    // A released session may still be inside LiStartConnection; its
    // callbacks keep going to it until it is out.
    if (s_connecting == 0)
        m_active_session = this;
    m_generation = ++m_session_generation;

    s_sessions++;
    brls::Application::getAudioPlayer()->suspend();

    m_video_decoder = m_provider->video_decoder();
    m_video_renderer = m_provider->video_renderer();
    m_audio_renderer = m_provider->audio_renderer();
}

AudioJitterStats MoonlightSession::audio_stats() const {
    return m_audio_renderer ? m_audio_renderer->jitter_stats()
                            : AudioJitterStats{};
}

MoonlightSession::~MoonlightSession() {
    release_downloads();
    if (m_debug_started)
        DebugMode::instance().streamEnded(m_debug_end);

    if (m_video_decoder) {
        delete m_video_decoder;
    }

    if (m_video_renderer) {
        delete m_video_renderer;
    }

    if (m_audio_renderer) {
        delete m_audio_renderer;
    }

    if (--s_sessions == 0)
        brls::Application::getAudioPlayer()->resume();

    if (m_active_session == this)
        m_active_session = nullptr;
}

void MoonlightSession::release(MoonlightSession* session) {
    if (session->m_pending == 0) {
        delete session;
        return;
    }
    // A start is in progress on its behalf: end it, and the last of its
    // callbacks deletes the session.
    session->m_released = true;
    session->interrupt();
}

bool MoonlightSession::settle() {
    m_pending--;
    if (!m_released)
        return false;
    if (m_pending == 0)
        delete this;
    return true;
}

// MARK: Connection callbacks

static const char* stages[] = {"STAGE_NONE",
                               "STAGE_PLATFORM_INIT",
                               "STAGE_NAME_RESOLUTION",
                               "STAGE_RTSP_HANDSHAKE",
                               "STAGE_CONTROL_STREAM_INIT",
                               "STAGE_VIDEO_STREAM_INIT",
                               "STAGE_AUDIO_STREAM_INIT",
                               "STAGE_INPUT_STREAM_INIT",
                               "STAGE_CONTROL_STREAM_START",
                               "STAGE_VIDEO_STREAM_START",
                               "STAGE_AUDIO_STREAM_START",
                               "STAGE_INPUT_STREAM_START"};

void MoonlightSession::connection_stage_starting(int stage) {
    brls::Logger::info("MoonlightSession: Starting: {}", stages[stage]);
}

void MoonlightSession::connection_stage_complete(int stage) {
    brls::Logger::info("MoonlightSession: Complete: {}", stages[stage]);
}

// Set by connection_stage_failed, which runs on the thread inside
// LiStartConnection; read there after it returns. One start at a time.
// Not thread_local: on Switch it crashes in the pool threads.
static std::atomic<int> s_failed_stage{-1};
static std::atomic<int> s_failed_error{0};

void MoonlightSession::connection_stage_failed(int stage, int error_code) {
    brls::Logger::error("MoonlightSession: Failed: {} with error code: {}", stages[stage], error_code);
    s_failed_stage = stage;
    s_failed_error = error_code;
}

void MoonlightSession::connection_started() {
    brls::Logger::info("MoonlightSession: Connection started");
    if (!m_active_session)
        return;

    m_active_session->m_stop_requested = false;
    m_active_session->m_is_active = true;
    m_active_session->m_log_due = true;
}

void MoonlightSession::connection_terminated(int error_code) {
    brls::Logger::info("MoonlightSession: Connection terminated with code: {}", error_code);

    // This runs on moonlight-common-c's termination thread. libnx cannot
    // detach threads, so on Switch the library joins this thread instead
    // (#328), and calling LiStopConnection() from here would deadlock waiting
    // for the thread that is waiting for us. Hand the work to the main thread.
    if (!m_active_session)
        return;

    const uint64_t generation = m_active_session->m_generation;
    brls::sync([generation, error_code] {
        if (m_active_session && m_active_session->m_generation == generation)
            m_active_session->handle_connection_terminated(error_code);
    });
}

void MoonlightSession::handle_connection_terminated(int error_code) {
    if (m_stop_requested) {
        brls::Logger::info("MoonlightSession: Termination acknowledged after stop request");
        m_is_active = false;
        m_is_terminated = true;
        release_downloads();
        return;
    }

    log_stream(error_code ? "lost(" + std::to_string(error_code) + ")" : "host");
    m_bitrate.reset();
    if (error_code)
        DebugMode::instance().event("error", m_debug_end);

    // No video packet ever arrived, so a reconnect would only wait again.
    // Usually the PC's firewall is dropping the video port.
    if (error_code == ML_ERROR_NO_VIDEO_TRAFFIC) {
        brls::Logger::info("MoonlightSession: No video traffic from the host");
        m_termination_error = error_code;
        m_is_active = false;
        m_is_terminated = true;
        release_downloads();
        return;
    }

    // A capacity-test stage must report the drop, not hide it by reconnecting.
    if (error_code != 0 && !m_config_override) {
        brls::Logger::info("MoonlightSession: Reconnection attempt");

        // Connection is already terminated here; avoid toggling the user stop flag.
        LiStopConnection();

        start([](const GSResult<bool>& result) {
            if (result.isSuccess()) {
                brls::Logger::info("MoonlightSession: Reconnected");
            } else {
                brls::Logger::info("MoonlightSession: Reconnection failed");
                if (m_active_session) {
                    m_active_session->m_is_active = false;
                    m_active_session->m_is_terminated = true;
                }
            }
        }, m_is_sunshine);
        return;
    }

    m_is_active = false;
    m_is_terminated = true;
    release_downloads();
}

void MoonlightSession::connection_log_message(const char* format, ...) {
    va_list arglist;
    va_start(arglist, format);
    va_list copy;
    va_copy(copy, arglist);
    const int size = vsnprintf(NULL, 0, format, copy);
    va_end(copy);

    std::string message(size > 0 ? size : 0, ' ');
    if (size > 0)
        vsnprintf(message.data(), message.size() + 1, format, arglist);
    va_end(arglist);

    while (!message.empty() && (message.back() == '\n' || message.back() == '\r'))
        message.pop_back();

    s_stream_events.note(message);

    // Pass the text as an argument: library messages may contain { or }.
    brls::Logger::info("{}", message);
}

void MoonlightSession::connection_rumble(unsigned short controller,
                                         unsigned short lowFreqMotor,
                                         unsigned short highFreqMotor) {
    MoonlightInputManager::instance().handleRumble(controller, lowFreqMotor,
                                                   highFreqMotor);
}


void MoonlightSession::connection_rumble_triggers(uint16_t controllerNumber, 
                                                  uint16_t leftTriggerMotor, 
                                                  uint16_t rightTriggerMotor) 
{
    // MoonlightInputManager::instance().handleRumbleTriggers(controllerNumber, leftTriggerMotor, rightTriggerMotor);                                                
}

void MoonlightSession::connection_status_update(int connection_status) {
    if (m_active_session) {
        m_active_session->m_connection_status_is_poor =
            connection_status == CONN_STATUS_POOR;
    }
}

void MoonlightSession::connection_set_hdr_mode(bool use_hdr) {
    if (m_active_session) {
        m_active_session->m_use_hdr = use_hdr;
    }
}

// MARK: Video decoder callbacks

int MoonlightSession::video_decoder_setup(int video_format, int width,
                                          int height, int redraw_rate,
                                          void* context, int dr_flags) {
    m_video_format = video_format;
    m_stream_width = width;
    m_stream_height = height;
    m_stream_fps = redraw_rate;
    if (m_active_session && m_active_session->m_video_decoder) {
        return m_active_session->m_video_decoder->setup(
            video_format, width, height, redraw_rate, context, dr_flags);
    }
    return DR_OK;
}

void MoonlightSession::video_decoder_start() {
    if (m_active_session && m_active_session->m_video_decoder) {
        m_active_session->m_video_decoder->start();
    }
}

void MoonlightSession::video_decoder_stop() {
    if (m_active_session && m_active_session->m_video_decoder) {
        m_active_session->m_video_decoder->stop();
    }
}

void MoonlightSession::video_decoder_cleanup() {
    if (m_active_session && m_active_session->m_video_decoder) {
        m_active_session->m_video_decoder->cleanup();
    }
}

int MoonlightSession::video_decoder_submit_decode_unit(
    PDECODE_UNIT decode_unit) {
    if (m_active_session && m_active_session->m_video_decoder) {
        return m_active_session->m_video_decoder->submit_decode_unit(
            decode_unit);
    }
    return DR_OK;
}

// MARK: Audio callbacks

int MoonlightSession::audio_renderer_init(
    int audio_configuration, const POPUS_MULTISTREAM_CONFIGURATION opus_config,
    void* context, int ar_flags) {
    if (m_active_session && m_active_session->m_audio_renderer) {
        return m_active_session->m_audio_renderer->init(
            audio_configuration, opus_config, context, ar_flags);
    }
    return DR_OK;
}

void MoonlightSession::audio_renderer_start() {
    if (m_active_session && m_active_session->m_audio_renderer) {
        m_active_session->m_audio_renderer->start();
    }
}

void MoonlightSession::audio_renderer_stop() {
    if (m_active_session && m_active_session->m_audio_renderer) {
        m_active_session->m_audio_renderer->stop();
    }
}

void MoonlightSession::audio_renderer_cleanup() {
    if (m_active_session && m_active_session->m_audio_renderer) {
        m_active_session->m_audio_renderer->cleanup();
    }
}

void MoonlightSession::audio_renderer_decode_and_play_sample(
    char* sample_data, int sample_length) {
    if (m_active_session && m_active_session->m_audio_renderer) {
        m_active_session->m_audio_renderer->decode_and_play_sample(
            sample_data, sample_length);
    }
}

// MARK: MoonlightSession

void MoonlightSession::start(ServerCallback<bool> callback, bool is_sunshine) {
    m_is_sunshine = is_sunshine;
    m_stop_requested = false;
    m_interrupted = false;
    m_restart_due = false;
    m_display_size_changed_ms = 0;
    m_launched = false;
    m_is_terminated = false;
    m_rtt_ms = m_rtt_max_ms = 0;
    m_latency_recent.clear();
    {
        std::lock_guard<std::mutex> guard(m_latency_session_lock);
        m_latency_session.clear();
    }
    input_latency().reset();
    m_termination_error = 0;

    LiInitializeStreamConfiguration(&m_config);

    m_started_handheld = Settings::is_handheld();
    m_choice = Settings::instance().stream_for(m_address);
    const int resolution = m_choice.resolution;
    int nativeW = 0, nativeH = 0;
    if (resolution == -1) {
        nativeH = Application::windowHeight;
        nativeW = Application::windowWidth;
    }
    auto [w, h] = stream_size_for(resolution, nativeW, nativeH,
                                  Settings::instance().native_resolution_scale());

    VideoCodec codec = Settings::instance().video_codec();
    m_config.width = w;
    m_config.height = h;
    m_config.fps = m_choice.fps;
    m_config.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
    m_config.packetSize = 1392;
    m_config.streamingRemotely = STREAM_CFG_AUTO;
    m_config.bitrate = m_choice.bitrate;
    if (m_config_override) {
        m_config.width = m_config_override->width;
        m_config.height = m_config_override->height;
        m_config.fps = m_config_override->fps;
        m_config.bitrate = m_config_override->bitrate_kbps;
        codec = m_config_override->codec;
    }
    brls::Logger::info("MoonlightSession: {}, {}x{} @ {} FPS, {} kbps",
                       m_config_override ? "test"
                       : m_started_handheld ? "handheld" : "docked",
                       m_config.width, m_config.height, m_config.fps,
                       m_config.bitrate);
    m_config.encryptionFlags = m_is_sunshine ? ENCFLG_ALL : ENCFLG_VIDEO;

    switch (codec) {
    case H264:
        m_config.supportedVideoFormats = VIDEO_FORMAT_H264;
        break;
    case H265:
        m_config.supportedVideoFormats = VIDEO_FORMAT_H265;
            if (Settings::instance().request_hdr())
                m_config.supportedVideoFormats |= VIDEO_FORMAT_H265_MAIN10;
        break;
    default:
        break;
    }

    LiInitializeConnectionCallbacks(&m_connection_callbacks);
    m_connection_callbacks.stageStarting = connection_stage_starting;
    m_connection_callbacks.stageComplete = connection_stage_complete;
    m_connection_callbacks.stageFailed = connection_stage_failed;
    m_connection_callbacks.connectionStarted = connection_started;
    m_connection_callbacks.connectionTerminated = connection_terminated;
    m_connection_callbacks.logMessage = connection_log_message;
    m_connection_callbacks.rumble = connection_rumble;
    m_connection_callbacks.rumbleTriggers = connection_rumble_triggers;
    m_connection_callbacks.connectionStatusUpdate = connection_status_update;
    m_connection_callbacks.setHdrMode = connection_set_hdr_mode;
    m_connection_callbacks.inputLatencyReport = connection_input_latency_report;

    LiInitializeVideoCallbacks(&m_video_callbacks);
    m_video_callbacks.setup = video_decoder_setup;
    m_video_callbacks.start = video_decoder_start;
    m_video_callbacks.stop = video_decoder_stop;
    m_video_callbacks.cleanup = video_decoder_cleanup;
    m_video_callbacks.submitDecodeUnit = video_decoder_submit_decode_unit;

    if (m_video_decoder) {
        m_video_callbacks.capabilities = m_video_decoder->capabilities();
    }

    LiInitializeAudioCallbacks(&m_audio_callbacks);
    m_audio_callbacks.init = audio_renderer_init;
    m_audio_callbacks.start = audio_renderer_start;
    m_audio_callbacks.stop = audio_renderer_stop;
    m_audio_callbacks.cleanup = audio_renderer_cleanup;
    m_audio_callbacks.decodeAndPlaySample =
        audio_renderer_decode_and_play_sample;

    if (m_audio_renderer) {
        m_audio_callbacks.capabilities = m_audio_renderer->capabilities();
    }

    // Downloads stay off the network while streaming. Connecting starts only
    // once the service has stopped; a reconnect finds the hold already in
    // force and goes straight on.
    if (!m_download_hold || m_download_hold->ended)
        m_download_hold = std::make_shared<DownloadHold>();
    std::shared_ptr<DownloadHold> hold = m_download_hold;

    auto connect = [this, hold, callback]() {
        if (m_interrupted) {
            hold->release();
            callback(GSResult<bool>::failure(""));
            return;
        }
        m_pending++;
        GameStreamClient::instance().start(
            m_address, m_config, m_app_id, [this, hold, callback](auto result) {
                if (settle())
                    return;
                if (result.isSuccess()) {
                    m_launched = true;
                    m_config = result.value();
                    m_pending++;
                    const auto run = [this, hold, callback]() {
                        if (settle())
                            return;
                        m_pending++;
                        s_connecting++;
                        m_active_session = this;
                        brls::async([this, hold, callback]() mutable {
                            auto m_data =
                                GameStreamClient::instance().server_data(m_address);

                            s_failed_stage = -1;
                            s_failed_error = 0;
                            s_stream_events.reset();
                            // The game may have just opened on the PC: the
                            // callback's owner closes it.
                            int result = m_interrupted ? -1 : LiStartConnection(
                                &m_data.serverInfo, &m_config, &m_connection_callbacks,
                                &m_video_callbacks, &m_audio_callbacks, NULL, 0, NULL, 0);

                            // Say which step failed and which ports it needs, so a
                            // firewall can be told apart from a decoder problem.
                            std::string error;
                            if (result != 0) {
                                brls::Logger::error(
                                    "MoonlightSession: LiStartConnection failed: {}",
                                    result);
                                LiStopConnection();

                                if (s_failed_stage >= 0) {
                                    char ports[128] = {};
                                    LiStringifyPortFlags(
                                        LiGetPortFlagsFromStage(s_failed_stage.load()), ", ",
                                        ports, sizeof(ports));
                                    error = brls::getStr("error/stream_start_stage",
                                                         LiGetStageName(s_failed_stage.load()),
                                                         s_failed_error.load());
                                    if (ports[0])
                                        error += "\n" + brls::getStr(
                                                             "error/stream_start_ports",
                                                             std::string(ports));
                                } else {
                                    error = "error/stream_start"_i18n;
                                }
                            }

                            // Callers touch the UI, so answer on the main thread
                            // like the rest of the start path does.
                            const std::string hostApp = m_data.serverInfoAppVersion;
                            const unsigned short httpsPort = m_data.httpsPort;
                            const std::string host = m_data.address;  // without the port
                            brls::sync([this, hold, callback, result, error, hostApp, httpsPort, host]() {
                                s_connecting--;
                                // Stopped while it connected: stop() could only
                                // interrupt, and a start that got through anyway
                                // is undone here.
                                const bool stopped = m_stop_requested || m_released;
                                if (result == 0 && stopped)
                                    LiStopConnection();
                                const bool gone = settle();
                                // One start at a time; a released one goes
                                // without starting.
                                while (s_connecting == 0 && !s_waiting_starts.empty()) {
                                    const auto next = s_waiting_starts.front();
                                    s_waiting_starts.erase(s_waiting_starts.begin());
                                    next();
                                }
                                if (gone)
                                    return;
                                // A failed start ends the stream, so downloads go on.
                                if (result != 0 || stopped) {
                                    hold->release();
                                    if (!m_interrupted)
                                        DebugMode::instance().event("error", error);
                                    callback(GSResult<bool>::failure(error));
                                    return;
                                }
                                if (hold->ended || m_config_override) {
                                } else if (m_debug_started) {
                                    DebugMode::instance().event("reconnect");
                                } else {
                                    m_debug_started = true;
                                    DebugMode::instance().streamStarted(host, httpsPort, hostApp,
                                                                        debug_video());
                                }
                                if (!hold->ended && !m_config_override && adapts_bitrate()) {
                                    const VideoCodec codec = (m_video_format & VIDEO_FORMAT_MASK_AV1)    ? AV1
                                                             : (m_video_format & VIDEO_FORMAT_MASK_H265) ? H265
                                                                                                         : H264;
                                    m_bitrate = std::make_unique<BitrateAdapter>(
                                        host, httpsPort, m_config.bitrate,
                                        min_recommended_bitrate_kbps(m_stream_width, m_stream_height,
                                                                     m_stream_fps, codec));
                                }
                                // The callback may close the view and delete
                                // the session: nothing touches it after.
                                const bool due = std::exchange(m_restart_due, false);
                                callback(GSResult<bool>::success(true));
                                if (due)
                                    brls::sync([] {
                                        if (MoonlightSession* session = MoonlightSession::activeSession())
                                            session->restart();
                                    });
                            });
                        });
                    };
                    if (s_connecting > 0)
                        s_waiting_starts.push_back(run);
                    else
                        run();
                } else {
                    brls::Logger::error(
                        "MoonlightSession: Failed to start stream: {}",
                        result.error().c_str());
                    hold->release();
                    callback(GSResult<bool>::failure(result.error()));
                }
            });
    };

    if (hold->held) {
        connect();
        return;
    }

    hold->held = true;
    transfers::suspend([hold, connect] {
        // On the UI thread, maybe after stop() or the destructor ended the
        // hold (they released it already, and `this` may be gone).
        brls::sync([hold, connect] {
            if (hold->ended) {
                hold->release();
                return;
            }
            connect();
        });
    });
}

// The video settings of this stream, for debug mode's info line.
std::string MoonlightSession::debug_video() const {
    const Settings& s = Settings::instance();
    JsonLine video;
    video.whole("w", m_config.width)
        .whole("h", m_config.height)
        .whole("fps", m_config.fps)
        .whole("kbps", m_config.bitrate)
        .text("codec", (m_config.supportedVideoFormats & VIDEO_FORMAT_MASK_AV1)    ? "AV1"
                       : (m_config.supportedVideoFormats & VIDEO_FORMAT_MASK_H265) ? "HEVC"
                                                                                   : "H.264")
        .flag("hdr", s.request_hdr())
        .whole("queue", s.frames_queue_size())
        .text("decoder", s.use_hw_decoding() ? "hw" : "sw")
        .flag("handheld", m_started_handheld);
    return video.bare();
}

bool MoonlightSession::adapts_bitrate() const {
    for (const Host& host : Settings::instance().hosts())
        if (host.has_address(m_address))
            return host.adaptiveBitrate;
    return false;
}

void MoonlightSession::stop(int terminate_app) {
    if (m_stop_requested)
        return;

    m_stop_requested = true;
    release_downloads();

    if (terminate_app) {
        GameStreamClient::instance().quit(m_address, [](auto _) {});
    }

    log_stream("stopped");
    m_bitrate.reset();
    // LiStopConnection must not run beside LiStartConnection: the start ends
    // on its own and its callback stops what got through.
    if (m_pending > 0)
        interrupt();
    else
        LiStopConnection();
}

void MoonlightSession::interrupt() {
    m_interrupted = true;
    LiInterruptConnection();
}

void MoonlightSession::restart(bool from_display) {
    // Queued from the decoder thread with brls::sync; the user may have
    // stopped the stream before it ran. Don't bring it back.
    if (m_stop_requested || m_is_terminated)
        return;
    // LiStopConnection must not run beside a start: ask again once it is back.
    if (m_pending > 0) {
        m_restart_due = true;
        return;
    }

    if (m_config_override) {
        // Capacity-test stage: count it as a lost connection instead.
        m_is_active = false;
        m_is_terminated = true;
        release_downloads();
        return;
    }

    log_stream(from_display ? "display" : "decoder");
    // A dock change is not a fault, so it stays out of the error log.
    if (!from_display)
        DebugMode::instance().event("error", "decoder");
    LiStopConnection();

    start([](const GSResult<bool>& result) {
        if (result.isSuccess()) {
            brls::Logger::info("MoonlightSession: Reconnected");
        } else {
            brls::Logger::info("MoonlightSession: Reconnection failed");
            if (m_active_session) {
                m_active_session->m_is_active = false;
                m_active_session->m_is_terminated = true;
                m_active_session->release_downloads();
            }
        }
    }, m_active_session->m_is_sunshine);
}

void MoonlightSession::follow_display_size() {
    // With the Native resolution the stream follows the display, so docking
    // or undocking reconnects at the new size once it has settled. A capacity
    // test keeps its own size.
    // Not while a start is in progress: restart() would only queue it again.
    if (m_choice.resolution != -1 || m_config_override || m_pending > 0 || m_restart_due)
        return;

    const auto [width, height] = stream_size_for(m_choice.resolution, Application::windowWidth,
                                                 Application::windowHeight,
                                                 Settings::instance().native_resolution_scale());
    if (width == m_config.width && height == m_config.height) {
        m_display_size_changed_ms = 0;
        return;
    }

    const uint64_t now = LiGetMillis();
    if (m_display_size_changed_ms == 0)
        m_display_size_changed_ms = now;
    if (now - m_display_size_changed_ms < 1000)
        return;

    brls::Logger::info("MoonlightSession: display changed from {}x{} to {}x{}, reconnecting",
                       m_config.width, m_config.height, width, height);
    restart(true);
}

void MoonlightSession::set_suspended(bool suspended) {
    if (m_suspended == suspended)
        return;

    m_suspended = suspended;
    brls::Logger::info("MoonlightSession: rendering {}",
                       suspended ? "suspended" : "resumed");

    // The renderer belongs to the decoder callbacks, so let draw() reset it
    // on the render thread instead of reaching for it from here.
    if (!suspended)
        m_invalidate_renderer_pending = true;
}

void MoonlightSession::draw(NVGcontext* vg, int width, int height) {
    // Off screen nothing we draw is shown, and during a sleep the graphics
    // service may be going away underneath us.
    if (m_suspended)
        return;

#ifdef PLATFORM_SWITCH
    if (m_is_active)
        follow_display_size();
#endif

    if (m_video_decoder && m_video_renderer) {
        if (m_invalidate_renderer_pending) {
            m_invalidate_renderer_pending = false;
            m_video_renderer->invalidateHardwareResources();
        }

        AVFrameHolder::instance().get(
            [this, vg, width, height](AVFrame* frame) {
                if (frame->pts != AV_NOPTS_VALUE)
                    input_latency().picked((uint32_t)frame->pts, LiGetMicroseconds());
                m_video_renderer->setTargetRect(m_video_rect[0], m_video_rect[1],
                                                m_video_rect[2], m_video_rect[3]);
                m_video_renderer->draw(vg, width, height, frame, m_video_format);
                m_has_shown = true;
            });

        const uint64_t now = LiGetMillis();
        if (m_last_stats_update_ms == 0 || now - m_last_stats_update_ms >= 250) {
            m_session_stats.video_decode_stats =
                *m_video_decoder->video_decode_stats();
            m_session_stats.video_render_stats =
                *m_video_renderer->video_render_stats();
            m_last_stats_update_ms = now;
            collect_input_latency();
            uint32_t rtt = 0;
            if (LiGetEstimatedRttInfo(&rtt, nullptr)) {
                m_rtt_ms = rtt;
                m_rtt_max_ms = std::max(m_rtt_max_ms, rtt);
            }
        }
    }
}
