#include "StreamLog.hpp"

#include <cstdio>
#include <cstdlib>

std::string formatStreamSummary(const StreamSummary& s) {
    const uint64_t frames = uint64_t{s.received_frames} + s.lost_frames;
    const double lostPercent = frames ? 100.0 * s.lost_frames / frames : 0.0;
    const std::string buffer = s.receive_buffer > 0 ? std::to_string(s.receive_buffer) : "?";
    char line[640];
    std::snprintf(line, sizeof line,
                  "%s v%s %s %dx%d@%d %s time=%llus asked=%.1fMbps got=%.1fMbps peak=%.1fMbps "
                  "frames=%u lost=%u(%.2f%%) idr=%u rfi=%u rfi_recovered=%u decoder_overflow=%u dropped=%zu "
                  "decode=%.2fms nvdec=%.0fMHz nvdec_top=%.0f%% rtt=%ums rtt_max=%ums upscaling=%s rcvbuf=%s host=%.2fms host_max=%.1fms poll=%.2fms end=%s\n",
                  s.date.c_str(), s.version.c_str(), s.handheld ? "handheld" : "docked", s.width,
                  s.height, s.fps, s.codec.c_str(), static_cast<unsigned long long>(s.seconds),
                  s.asked_kbps / 1000, s.average_kbps / 1000, s.peak_kbps / 1000,
                  static_cast<unsigned>(s.received_frames), static_cast<unsigned>(s.lost_frames),
                  lostPercent, static_cast<unsigned>(s.idr_requests),
                  static_cast<unsigned>(s.rfi_requests),
                  static_cast<unsigned>(s.rfi_recoveries),
                  static_cast<unsigned>(s.decoder_overflows), s.dropped_frames, s.decode_ms,
                  s.decoder_mhz, s.decoder_top_percent, static_cast<unsigned>(s.rtt_ms), static_cast<unsigned>(s.rtt_max_ms),
                  s.upscaling ? "on" : "off", buffer.c_str(), s.host_ms, s.host_max_ms, s.poll_ms,
                  s.end.c_str());
    std::string tail;
    if (!s.input_latency.empty())
        tail += " " + s.input_latency;
    if (!s.audio.empty())
        tail += " " + s.audio;
    if (tail.empty())
        return line;
    std::string withTail = line;
    withTail.insert(withTail.size() - 1, tail);
    return withTail;
}

std::string formatCapacityAudio(const CapacityAudioLine& l) {
    const double cutPct =
        l.packets ? 100.0 * (static_cast<uint64_t>(l.dropped) + l.emptyArrivals) / l.packets : 0.0;
    char head[400];
    std::snprintf(head, sizeof head,
                  "%s stage=%d/%d bitrate=%dkbps window: packets=%u expected=%u underruns=%u "
                  "dropped=%u empty_arrivals=%u concealed=%u cut_pct=%.2f sound=%s session_total: ",
                  l.date.c_str(), l.stage, l.stages, l.bitrateKbps, static_cast<unsigned>(l.packets),
                  static_cast<unsigned>(l.expected), static_cast<unsigned>(l.underruns),
                  static_cast<unsigned>(l.dropped), static_cast<unsigned>(l.emptyArrivals),
                  static_cast<unsigned>(l.concealed), cutPct, l.sound.c_str());
    return head + (l.sessionTotal.empty() ? std::string("audio=none") : l.sessionTotal) + "\n";
}

void StreamEvents::note(std::string_view message) {
    constexpr std::string_view kBuffer = "Actual receive buffer size: ";
    if (message.starts_with("IDR frame request sent"))
        idr_requests++;
    else if (message.starts_with("Invalidate reference frame request sent"))
        rfi_requests++;
    else if (message.starts_with("Next post-invalidation frame") && message.ends_with("(P-frame)"))
        rfi_recoveries++;
    else if (message.starts_with("Video decode unit queue overflow"))
        decoder_overflows++;
    else if (message.starts_with(kBuffer))
        receive_buffer = std::atoi(std::string(message.substr(kBuffer.size())).c_str());
}

void StreamEvents::reset() {
    idr_requests = 0;
    rfi_requests = 0;
    rfi_recoveries = 0;
    decoder_overflows = 0;
    receive_buffer = 0;
}

bool appendCapped(const std::string& path, const std::string& entry, size_t maxBytes) {
    std::string old;
    if (std::FILE* in = std::fopen(path.c_str(), "rb")) {
        char buffer[4096];
        while (const size_t n = std::fread(buffer, 1, sizeof buffer, in))
            old.append(buffer, n);
        std::fclose(in);
    }

    const bool full = old.size() + entry.size() > maxBytes;
    if (full) {
        // Down to half, so the file is not rewritten at every stream.
        const size_t keep = maxBytes / 2 > entry.size() ? maxBytes / 2 - entry.size() : 0;
        const size_t from = old.size() > keep ? old.size() - keep : 0;
        const size_t lineEnd = from > 0 ? old.find('\n', from - 1) : std::string::npos;
        old = from == 0 ? old : lineEnd == std::string::npos ? "" : old.substr(lineEnd + 1);
        old += entry;
    }

    std::FILE* out = std::fopen(path.c_str(), full ? "wb" : "ab");
    if (!out)
        return false;
    const std::string& text = full ? old : entry;
    const bool written = std::fwrite(text.data(), 1, text.size(), out) == text.size();
    return std::fclose(out) == 0 && written;
}
