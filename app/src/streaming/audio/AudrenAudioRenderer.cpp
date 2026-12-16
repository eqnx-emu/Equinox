#ifdef __SWITCH__

#include "AudrenAudioRenderer.hpp"
#include <Settings.hpp>
#include <borealis.hpp>
#include <algorithm>
#include <climits>
#include <inttypes.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include "emu/DataRoot.hpp"
#include "AudioCrossfade.hpp"

static const uint8_t m_sink_channels[] = {0, 1};

namespace {

// The pump period: audren takes queued buffers at least this often.
constexpr s64 AUDIO_PUMP_PERIOD_NS = 5000000;

// Marker files on the SD card pick the start to compare on one build. They are
// read at init only. With no marker the default runs: fade-only, pumped, no reserve.
AudioMode audioModeFromMarkers() {
    auto exists = [](const char* name) {
        const std::string path = std::string(emu::kDataRoot) + "/debug/" + name;
        if (FILE* f = fopen(path.c_str(), "rb")) {
            fclose(f);
            return true;
        }
        return false;
    };
    if (exists("audio-legacy"))
        return AudioMode::Legacy;
    if (exists("audio-fade-reserve"))
        return AudioMode::FadeReserve;
    // audio-fade-only is the default now; the marker still works and changes nothing.
    return AudioMode::FadeOnly;
}

void applyVolume(s16* buffer, size_t sampleCount, int volume) {
    if (volume == 100)
        return;

    for (size_t i = 0; i < sampleCount; i++) {
        const int scaled = (static_cast<int>(buffer[i]) * volume) / 100;
        buffer[i] = static_cast<s16>(std::min<int>(SHRT_MAX, std::max<int>(SHRT_MIN, scaled)));
    }
}

} // namespace

static const AudioRendererConfig m_ar_config = {
    .output_rate = AudioRendererOutputRate_48kHz,
    .num_voices = 24,
    .num_effects = 0,
    .num_sinks = 1,
    .num_mix_objs = 1,
    .num_mix_buffers = 2,
};

int AudrenAudioRenderer::init(int audio_configuration,
                              const POPUS_MULTISTREAM_CONFIGURATION opus_config,
                              void* context, int ar_flags) {
    m_channel_count = opus_config->channelCount;
    m_sample_rate = opus_config->sampleRate;
    m_frame_samples = opus_config->samplesPerFrame > 0
                          ? opus_config->samplesPerFrame
                          : AUDREN_SAMPLES_PER_FRAME_48KHZ;
    m_buffer_size = m_frame_samples * m_channel_count * sizeof(s16);
    m_jitter = AudioJitter(AudioJitter::configFor(audioModeFromMarkers()));
    m_fade.assign(FADE_FRAMES * static_cast<size_t>(m_channel_count), 0);
    m_fade_frames = 0;

    brls::Logger::info("Audren: Init with channels: {}, sample rate: {}, frame: {} samples",
                       m_channel_count, m_sample_rate, m_frame_samples);

    m_decoded_buffer = (s16*)malloc(m_buffer_size);

    int error;
    m_decoder = opus_multistream_decoder_create(
        opus_config->sampleRate, opus_config->channelCount,
        opus_config->streams, opus_config->coupledStreams, opus_config->mapping,
        &error);

    memset(&m_driver, 0, sizeof(m_driver));
    memset(m_wavebufs, 0, sizeof(m_wavebufs));

    int mempool_size =
        (m_buffer_size * BUFFER_COUNT + (AUDREN_MEMPOOL_ALIGNMENT - 1)) &
        ~(AUDREN_MEMPOOL_ALIGNMENT - 1);
    mempool_ptr = memalign(AUDREN_MEMPOOL_ALIGNMENT, mempool_size);

    // moonlight-common-c does not call cleanup() when init() fails, so free
    // what was allocated here on every failure path.
    if (!mempool_ptr) {
        brls::Logger::error("Audren: mempool alloc failed");
        cleanup();
        return -1;
    }

    Result rc = audrenInitialize(&m_ar_config);
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrenInitialize: {:x}", rc);
        cleanup();
        return -1;
    }

    rc = audrvCreate(&m_driver, &m_ar_config, m_channel_count);
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrvCreate: {:x}", rc);
        audrenExit();
        cleanup();
        return -1;
    }

    for (int i = 0; i < BUFFER_COUNT; i++) {
        m_wavebufs[i].data_raw = mempool_ptr;
        m_wavebufs[i].size = mempool_size;
        m_wavebufs[i].start_sample_offset = i * m_frame_samples;
        m_wavebufs[i].end_sample_offset =
            m_wavebufs[i].start_sample_offset + m_frame_samples;
    }

    int mpid = audrvMemPoolAdd(&m_driver, mempool_ptr, mempool_size);
    audrvMemPoolAttach(&m_driver, mpid);

    audrvDeviceSinkAdd(&m_driver, AUDREN_DEFAULT_DEVICE_NAME, m_channel_count,
                       m_sink_channels);

    rc = audrenStartAudioRenderer();
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrenStartAudioRenderer: {:x}", rc);
    }

    audrvVoiceInit(&m_driver, 0, m_channel_count, PcmFormat_Int16,
                   m_sample_rate);
    audrvVoiceSetDestinationMix(&m_driver, 0, AUDREN_FINAL_MIX_ID);

    for (int i = 0; i < m_channel_count; i++) {
        for (int j = 0; j < m_channel_count; j++) {
            audrvVoiceSetMixFactor(&m_driver, 0, i == j ? 1.0f : 0.0f, i, j);
        }
    }

    audrvVoiceStart(&m_driver, 0);
    // A reserve holds the voice paused until the decoder has enough audio.
    if (m_jitter.config().reserveMs > 0)
        audrvVoiceSetPaused(&m_driver, 0, true);

    m_inited_driver = true;

    if (m_jitter.config().pump) {
        m_pump_stop = false;
        // An exception must not cross moonlight-common-c's C code, so a failed
        // thread makes init() return an error, and cleanup() closes the driver.
        try {
            m_pump = std::thread(&AudrenAudioRenderer::pump_loop, this);
        } catch (...) {
            brls::Logger::error("Audren: pump thread not created");
            cleanup();
            return -1;
        }
    }

    brls::Logger::info("Audren: Init done!");

    return DR_OK;
}

void AudrenAudioRenderer::cleanup() {
    brls::Logger::info("Audren: Cleanup... dropped {} late packets",
                       m_jitter.stats().dropped);

    // The pump stops first: it must not touch the driver once it is closed.
    m_pump_stop = true;
    if (m_pump.joinable())
        m_pump.join();

    // Stop and close the driver before freeing the memory pool it still uses.
    if (m_inited_driver) {
        std::lock_guard<std::mutex> lock(m_driver_mutex);
        m_inited_driver = false;
        audrvVoiceStop(&m_driver, 0);
        audrvClose(&m_driver);
        audrenExit();
    }

    if (m_decoder) {
        opus_multistream_decoder_destroy(m_decoder);
        m_decoder = nullptr;
    }

    if (m_decoded_buffer) {
        free(m_decoded_buffer);
        m_decoded_buffer = nullptr;
    }

    if (mempool_ptr) {
        free(mempool_ptr);
        mempool_ptr = nullptr;
    }

    brls::Logger::info("Audren: Cleanup done!");
}

// Audio handed to audren and not played yet. Counted from the wave buffer
// states rather than the voice's played-sample counter, which restarts when
// the voice runs dry and restarts.
int AudrenAudioRenderer::queued_ms() {
    int pending = 0;
    for (int i = 0; i < BUFFER_COUNT; i++) {
        if (m_wavebufs[i].state == AudioDriverWaveBufState_Waiting ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Queued ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Playing)
            pending++;
    }
    return pending * m_frame_samples * 1000 / m_sample_rate;
}

void AudrenAudioRenderer::decode_and_play_sample(char* data, int length) {
    if (!m_inited_driver || !m_decoder || !m_decoded_buffer) {
        brls::Logger::error("Audren: Invalid call of decode_and_play_sample");
        return;
    }

    // Always decode, even packets we drop, so the Opus decoder state stays
    // continuous. A NULL packet asks Opus for packet loss concealment.
    const int decoded = opus_multistream_decode(
        m_decoder, (const unsigned char*)data, data ? length : 0,
        m_decoded_buffer, m_frame_samples, 0);
    if (decoded <= 0)
        return;

    // Everything below touches the driver and the wave buffers, which the pump also uses.
    std::lock_guard<std::mutex> lock(m_driver_mutex);

    // Refresh the wave buffer states once per packet.
    audrvUpdate(&m_driver);

    const ssize_t index = free_wavebuf_index();
    const int64_t nowMs = static_cast<int64_t>(armTicksToNs(armGetSystemTick()) / 1000000);
    const AudioJitter::Decision verdict = m_jitter.onPacket(
        {static_cast<int>(LiGetPendingAudioDuration()), queued_ms(), index >= 0,
         decoded * 1000 / m_sample_rate, data == nullptr, nowMs});

    // The start of a dropped packet is kept, so the next packet kept can crossfade from it.
    if (verdict.saveStart) {
        m_fade_frames = std::min(static_cast<size_t>(decoded), FADE_FRAMES);
        memcpy(m_fade.data(), m_decoded_buffer,
               m_fade_frames * static_cast<size_t>(m_channel_count) * sizeof(s16));
    }
    if (verdict.drop)
        return;

    if (verdict.crossfade)
        crossfadeAudio(m_fade.data(), m_decoded_buffer,
                       std::min(static_cast<size_t>(decoded), m_fade_frames), m_channel_count);
    if (verdict.fadeIn)
        applyFadeIn(m_decoded_buffer, static_cast<size_t>(decoded), m_channel_count, FADE_FRAMES);
    applyVolume(m_decoded_buffer, static_cast<size_t>(decoded) * m_channel_count,
                Settings::instance().get_volume());

    AudioDriverWaveBuf* wavebuf = &m_wavebufs[index];
    const size_t bytes = static_cast<size_t>(decoded) * m_channel_count * sizeof(s16);
    void* dst = static_cast<char*>(mempool_ptr) + index * m_buffer_size;
    memcpy(dst, m_decoded_buffer, bytes);
    armDCacheFlush(dst, bytes);

    wavebuf->end_sample_offset = wavebuf->start_sample_offset + decoded;
    audrvVoiceAddWaveBuf(&m_driver, 0, wavebuf);

    // While the reserve rebuilds the voice stays paused and the buffers wait in audren.
    // The restart check stays from before: it covers a voice that stopped itself.
    if (m_jitter.config().reserveMs > 0)
        audrvVoiceSetPaused(&m_driver, 0, !verdict.play);
    if (verdict.play && !audrvVoiceIsPlaying(&m_driver, 0))
        audrvVoiceStart(&m_driver, 0);
    audrvUpdate(&m_driver);
}

int AudrenAudioRenderer::capabilities() {
    return 0;
}

void AudrenAudioRenderer::pump_loop() {
    // libnx starts a std::thread at 0x3B, the lowest priority, so the UI could
    // delay the pump. Lower runs first: 0x1F puts it above the UI (0x20, main.cpp)
    // and in the same tier as moonlight-common-c's AudioRecv and AudioDec
    // (PlatformStuff.c:122). The input poll (0x1E) stays above it.
    if (R_FAILED(svcSetThreadPriority(CUR_THREAD_HANDLE, 0x1F))) {
        brls::Logger::error("Audren: pump priority 0x1F not set");
    }

    // Core 1 when three or four cores are allowed. The UI stays on core 0
    // (main.cpp preferSwitchCore). moonlight puts VideoRecv and InputSend on
    // core 1; they block on the network. With four cores the audio decode is on
    // core 2 and the video decode on core 3. With three, the audio decode is on
    // core 1 as well, so the pump shares that core with it; the pump's work is short.
    s32 preferredCore = -1;
    u64 affinityMask = 0;
    if (R_SUCCEEDED(svcGetThreadCoreMask(&preferredCore, &affinityMask, CUR_THREAD_HANDLE))) {
        int ordinal = __builtin_popcountll(affinityMask) >= 3 ? 1 : 0;
        s32 targetCore = -1;
        for (s32 core = 0; core < 4 && targetCore < 0; core++) {
            if (((affinityMask & (1ULL << core)) != 0) && ordinal-- == 0) {
                targetCore = core;
            }
        }
        if (targetCore >= 0 && targetCore != preferredCore) {
            if (R_FAILED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, targetCore, static_cast<u32>(affinityMask)))) {
                brls::Logger::error("Audren: pump core {} not set", targetCore);
            }
        }
    }

    while (!m_pump_stop.load()) {
        {
            std::lock_guard<std::mutex> lock(m_driver_mutex);
            audrvUpdate(&m_driver);
        }
        svcSleepThread(AUDIO_PUMP_PERIOD_NS);
    }
}

ssize_t AudrenAudioRenderer::free_wavebuf_index() {
    for (int i = 0; i < BUFFER_COUNT; i++) {
        if (m_wavebufs[i].state == AudioDriverWaveBufState_Free ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Done) {
            return i;
        }
    }
    return -1;
}

#endif //__SWITCH__
