#include "AudioJitter.hpp"

#include <algorithm>
#include <cstdio>

namespace {

// libnx hands audren at most 4 buffers per audrvUpdate; the rest waits for the next packet.
constexpr int kInFlightBuffers = 4;

const char* modeName(AudioMode mode) {
    switch (mode) {
    case AudioMode::Legacy:
        return "legacy";
    case AudioMode::FadeOnly:
        return "fade-only";
    case AudioMode::FadeReserve:
        break;
    }
    return "fade-reserve";
}

} // namespace

AudioJitter::Config AudioJitter::configFor(AudioMode mode) {
    switch (mode) {
    case AudioMode::Legacy:
        return {mode, 0, false};
    case AudioMode::FadeOnly:
        return {mode, 0, true};
    case AudioMode::FadeReserve:
        break;
    }
    return {mode, RESERVE_MS, true};
}

AudioJitter::AudioJitter(Config config) : m_config(config), m_playing(config.reserveMs == 0) {
    m_stats.mode = config.mode;
}

AudioJitter::Decision AudioJitter::onPacket(const Packet& packet) {
    // The audio handed to audren plays until m_playEndMs. A packet that arrives
    // more than one packet time after that found the voice silent.
    if (m_started && m_playEndMs >= 0 && packet.nowMs > m_playEndMs + packet.packetMs) {
        if (!m_dry) {
            m_stats.underruns++;
            m_underrunPending = true;
        }
        m_dry = true;
        m_playEndMs = -1;
        if (m_config.reserveMs > 0)
            m_playing = false;
    }

    m_stats.packets++;
    if (packet.concealed)
        m_stats.concealed++;
    if (m_started) {
        m_stats.queuedCount++;
        m_stats.queuedSumMs += packet.queuedMs;
        m_stats.minQueuedMs = m_stats.minQueuedMs < 0
                                  ? packet.queuedMs
                                  : std::min(m_stats.minQueuedMs, packet.queuedMs);
    }

    if (packet.pendingMs > MAX_PENDING_MS || packet.queuedMs > MAX_QUEUED_MS || !packet.slotFree) {
        m_stats.dropped++;
        const bool saveStart = m_config.fade && !m_dropPending;
        if (m_config.fade)
            m_dropPending = true;
        if (m_playing)
            m_playEndMs = packet.nowMs + std::min(packet.queuedMs, kInFlightBuffers * packet.packetMs);
        return {true, m_playing, saveStart, false, false};
    }

    if (!m_playing && packet.queuedMs + packet.packetMs >= m_config.reserveMs)
        m_playing = true;
    if (m_playing) {
        m_started = true;
        m_dry = false;
        m_playEndMs = packet.nowMs + std::min(packet.queuedMs + packet.packetMs, kInFlightBuffers * packet.packetMs);
    }

    // A saved start from before a dry queue does not join the audio after it.
    const bool crossfade = m_dropPending && !m_underrunPending;
    const bool fadeIn = m_config.fade && m_underrunPending && packet.queuedMs == 0;
    m_dropPending = false;
    m_underrunPending = false;
    return {false, m_playing, false, crossfade, fadeIn};
}

void AudioJitter::reset() {
    m_stats = AudioJitterStats{};
    m_stats.mode = m_config.mode;
    m_playing = m_config.reserveMs == 0;
    m_started = false;
    m_dry = false;
    m_dropPending = false;
    m_underrunPending = false;
    m_playEndMs = -1;
}

void applyFadeIn(int16_t* samples, size_t frames, int channels, size_t rampFrames) {
    if (rampFrames == 0)
        return;
    const size_t ramp = std::min(frames, rampFrames);
    for (size_t f = 0; f < ramp; f++) {
        for (int c = 0; c < channels; c++) {
            int16_t& sample = samples[f * channels + c];
            sample = static_cast<int16_t>(static_cast<int>(sample) * static_cast<int>(f) /
                                          static_cast<int>(rampFrames));
        }
    }
}

std::string formatAudioJitter(const AudioJitterStats& stats) {
    if (stats.packets == 0)
        return "";
    const double avg = stats.queuedCount == 0
                           ? 0.0
                           : static_cast<double>(stats.queuedSumMs) / stats.queuedCount;
    char line[240];
    std::snprintf(line, sizeof line,
                  "audio mode=%s underruns=%u dropped=%u concealed=%u queue_min=%dms queue_avg=%.1fms",
                  modeName(stats.mode), stats.underruns, stats.dropped, stats.concealed,
                  stats.minQueuedMs, avg);
    return line;
}
