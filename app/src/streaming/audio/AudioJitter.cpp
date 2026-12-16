#include "AudioJitter.hpp"

#include <algorithm>
#include <cstdio>

namespace {

// libnx gives each voice 4 wave buffer slots (wavebufs[4] in audren.h). The slots
// refill only inside audrvUpdate, so without the pump the server holds at most 4
// buffers; the Legacy play-end estimate counts only those.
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

// When the audio audren holds stops playing, from `nowMs`. `audioAheadMs` is
// everything audren holds, the packet being judged included. The pump refills
// the slots every 5 ms, so every buffer counts; without it only 4 do.
int64_t playEndFrom(const AudioJitter::Config& config, int64_t nowMs, int audioAheadMs,
                    int packetMs) {
    const int playable = config.pump ? audioAheadMs
                                     : std::min(audioAheadMs, kInFlightBuffers * packetMs);
    return nowMs + playable;
}

} // namespace

AudioJitter::Config AudioJitter::configFor(AudioMode mode) {
    switch (mode) {
    case AudioMode::Legacy:
        return {mode, 0, false, false, MAX_QUEUED_MS};
    case AudioMode::FadeOnly:
        return {mode, 0, true, true, MAX_QUEUED_PUMP_MS};
    case AudioMode::FadeReserve:
        break;
    }
    return {mode, RESERVE_MS, true, true, MAX_QUEUED_PUMP_MS};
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

    if (m_lastArrivalMs >= 0) {
        const int gap = static_cast<int>(packet.nowMs - m_lastArrivalMs);
        m_stats.maxGapMs = std::max(m_stats.maxGapMs, gap);
        if (gap > GAP_ALERT_MS)
            m_stats.gapsOver20++;
    }
    m_lastArrivalMs = packet.nowMs;

    m_stats.packets++;
    if (packet.concealed)
        m_stats.concealed++;
    if (m_started) {
        m_stats.queuedCount++;
        m_stats.queuedSumMs += packet.queuedMs;
        if (packet.queuedMs == 0)
            m_stats.emptyArrivals++;
        m_stats.minQueuedMs = m_stats.minQueuedMs < 0
                                  ? packet.queuedMs
                                  : std::min(m_stats.minQueuedMs, packet.queuedMs);
    }

    if (packet.pendingMs > MAX_PENDING_MS || packet.queuedMs > m_config.queueCeilingMs ||
        !packet.slotFree) {
        m_stats.dropped++;
        const bool saveStart = m_config.fade && !m_dropPending;
        if (m_config.fade)
            m_dropPending = true;
        if (m_playing)
            m_playEndMs = playEndFrom(m_config, packet.nowMs, packet.queuedMs, packet.packetMs);
        return {true, m_playing, saveStart, false, false};
    }

    if (!m_playing && packet.queuedMs + packet.packetMs >= m_config.reserveMs)
        m_playing = true;
    if (m_playing) {
        m_started = true;
        m_dry = false;
        m_playEndMs = playEndFrom(m_config, packet.nowMs, packet.queuedMs + packet.packetMs,
                                  packet.packetMs);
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
    m_lastArrivalMs = -1;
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
                  "audio mode=%s underruns=%u dropped=%u concealed=%u queue_min=%dms "
                  "queue_avg=%.1fms gap_max=%dms gap_over20=%u empty_arrivals=%u",
                  modeName(stats.mode), stats.underruns, stats.dropped, stats.concealed,
                  stats.minQueuedMs, avg, stats.maxGapMs, stats.gapsOver20,
                  stats.emptyArrivals);
    return line;
}
