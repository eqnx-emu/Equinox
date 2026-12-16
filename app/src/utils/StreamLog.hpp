#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// One line per stream in stream.log, to tell a network problem from a decoder
// or a settings one afterwards. Never an address, a PC name or a key.
struct StreamSummary {
    std::string date, version, codec;
    std::string end;  // why it ended: stopped, host, decoder, lost(<error code>)
    bool handheld = false;
    int width = 0, height = 0, fps = 0;
    uint64_t seconds = 0;
    float asked_kbps = 0, average_kbps = 0, peak_kbps = 0;  // video only
    uint32_t received_frames = 0;
    uint32_t lost_frames = 0;        // never reached the decoder
    uint32_t idr_requests = 0, rfi_requests = 0;
    uint32_t rfi_recoveries = 0;     // losses recovered without a keyframe
    uint32_t decoder_overflows = 0;  // the decoder fell behind: these frames count as lost too
    size_t dropped_frames = 0;       // decoded, but late or early for the screen
    float decode_ms = 0;
    float host_ms = 0, host_max_ms = 0;  // the PC's capture and encode time, 0 when not sent
    float poll_ms = 0;                   // average time between two controller reads
    float decoder_mhz = 0, decoder_top_percent = 0;  // average clock, frames at the highest one
    uint32_t rtt_ms = 0, rtt_max_ms = 0;
    bool upscaling = false;
    int receive_buffer = 0;  // SO_RCVBUF of the video socket, 0 when unknown
    std::string input_latency;  // formatInputLatency(), empty without Solstice's marks
    std::string audio;          // formatAudioJitter(), empty when no audio was played
};

std::string formatStreamSummary(const StreamSummary& s);

// One line per connection-test stage in capacity-audio.log, kept apart from
// stream.log. The counts are the measured window of the stage; sessionTotal is
// formatAudioJitter() of the whole stream, warm-up included.
struct CapacityAudioLine {
    std::string date;
    int stage = 0, stages = 0, bitrateKbps = 0;
    uint32_t packets = 0, expected = 0, underruns = 0, dropped = 0;
    uint32_t emptyArrivals = 0, concealed = 0;
    std::string sound;         // "ok", "failed", "inconclusive", or "none" (stage ended in warm-up)
    std::string sessionTotal;  // formatAudioJitter(), empty when no packet arrived
};

std::string formatCapacityAudio(const CapacityAudioLine& line);

// What moonlight-common-c only tells through its log. Written by its threads.
struct StreamEvents {
    std::atomic<uint32_t> idr_requests{0}, rfi_requests{0}, rfi_recoveries{0},
        decoder_overflows{0};
    std::atomic<int> receive_buffer{0};

    void note(std::string_view message);
    void reset();
};

// Appends `entry`, dropping the oldest lines so the file stays within
// `maxBytes`. False when the file cannot be written.
bool appendCapped(const std::string& path, const std::string& entry, size_t maxBytes);
