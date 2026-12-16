#ifdef __SWITCH__

#include "IAudioRenderer.hpp"
#include <opus/opus_multistream.h>
#include <switch.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#pragma once

// One wave buffer holds exactly one Opus packet (5 ms at Sunshine's default),
// so a packet is handed to audren as soon as it is decoded.
#define BUFFER_COUNT 12

class AudrenAudioRenderer : public IAudioRenderer {
  public:
    AudrenAudioRenderer(){};
    ~AudrenAudioRenderer() { cleanup(); }

    int init(int audio_configuration,
             const POPUS_MULTISTREAM_CONFIGURATION opus_config, void* context,
             int ar_flags) override;
    void cleanup() override;
    void decode_and_play_sample(char* sample_data, int sample_length) override;
    int capabilities() override;
    AudioJitterStats jitter_stats() const override { return m_jitter.stats(); }

  private:
    ssize_t free_wavebuf_index();
    int queued_ms();
    // Runs audrvUpdate every 5 ms, so audren takes queued buffers without waiting
    // for the next packet. Started in init() for the pumped modes only.
    void pump_loop();

    OpusMSDecoder* m_decoder = nullptr;
    s16* m_decoded_buffer = nullptr;
    void* mempool_ptr = nullptr;

    AudioDriver m_driver;
    AudioDriverWaveBuf m_wavebufs[BUFFER_COUNT];
    // Held for every access to m_driver and m_wavebufs, by the decode path and the pump.
    std::mutex m_driver_mutex;
    std::thread m_pump;
    std::atomic<bool> m_pump_stop{false};

    bool m_inited_driver = false;
    int m_channel_count = 0;
    int m_sample_rate = 0;
    int m_frame_samples = 0;  // samples per channel in one Opus packet
    int m_buffer_size = 0;    // bytes in one wave buffer
    AudioJitter m_jitter;
    std::vector<s16> m_fade;  // the start of the packet dropped last, for the next crossfade
    size_t m_fade_frames = 0;
};

#endif // __SWITCH__
