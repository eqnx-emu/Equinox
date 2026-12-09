#include "InputLatency.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace {
float ms(int64_t us) { return us / 1000.0f; }

InputLatency::Stage stage(std::vector<float> values) {
    InputLatency::Stage s;
    if (values.empty())
        return s;
    std::sort(values.begin(), values.end());
    double sum = 0;
    for (float v : values)
        sum += v;
    s.mean = (float)(sum / values.size());
    s.median = values[values.size() / 2];
    s.p95 = values[std::min(values.size() - 1, values.size() * 95 / 100)];
    return s;
}
}  // namespace

void InputLatency::reset() {
    std::lock_guard lock(mutex);
    frames.fill({});
    hasPicked = false;
    pending.clear();
    done.clear();
}

InputLatency::Stamps& InputLatency::stampsLocked(uint32_t frame) {
    Stamps& s = frames[frame % kFrames];
    if (s.frame != frame)
        s = Stamps{frame};
    return s;
}

void InputLatency::received(uint32_t frame, uint64_t us) {
    std::lock_guard lock(mutex);
    stampsLocked(frame).received = us;
}

void InputLatency::decoded(uint32_t frame, uint64_t us) {
    std::lock_guard lock(mutex);
    Stamps& s = frames[frame % kFrames];
    if (s.frame == frame && !s.decoded)
        s.decoded = us;
}

void InputLatency::picked(uint32_t frame, uint64_t us) {
    std::lock_guard lock(mutex);
    Stamps& s = frames[frame % kFrames];
    if (s.frame == frame && !s.picked)
        s.picked = us;
    hasPicked = true;
    lastPicked = frame;
}

void InputLatency::refreshed(uint64_t us) {
    std::lock_guard lock(mutex);
    if (!hasPicked)
        return;
    hasPicked = false;
    Stamps& s = frames[lastPicked % kFrames];
    if (s.frame == lastPicked && s.picked && !s.shown) {
        s.shown = us;
        completeLocked();
    }
}

void InputLatency::report(uint32_t frame, uint64_t sentUs, uint32_t hostWaitUs, uint32_t hostSendUs) {
    std::lock_guard lock(mutex);
    if (pending.size() >= kMaxPending)
        pending.erase(pending.begin());
    pending.push_back({frame, sentUs, hostWaitUs, hostSendUs});
    completeLocked();
}

// A report is complete when its frame, or a later one if it was dropped, has
// been shown. Reports whose frames left the history are dropped.
void InputLatency::completeLocked() {
    std::erase_if(pending, [this](const Pending& p) {
        const Stamps& r = frames[p.frame % kFrames];
        if (r.frame != p.frame || !r.received || !r.decoded)
            return r.frame != p.frame && (int32_t)(r.frame - p.frame) > 0;
        for (uint32_t k = 0; k < kShownWithin; k++) {
            const Stamps& shown = frames[(p.frame + k) % kFrames];
            if (shown.frame != p.frame + k || !shown.shown)
                continue;
            Sample s;
            s.total = ms((int64_t)(shown.shown - p.sent));
            s.host_wait = ms(p.wait);
            s.host_send = ms(p.send);
            s.network = ms((int64_t)(r.received - p.sent) - p.wait - p.send);
            s.decode = ms((int64_t)(r.decoded - r.received));
            s.queue = ms((int64_t)(shown.picked - r.decoded));
            s.display = ms((int64_t)(shown.shown - shown.picked));
            s.shown_us = shown.shown;
            done.push_back(s);
            return true;
        }
        return false;
    });
}

std::vector<InputLatency::Sample> InputLatency::take() {
    std::lock_guard lock(mutex);
    return std::exchange(done, {});
}

InputLatency::Summary InputLatency::summarize(const std::vector<Sample>& samples) {
    Summary out;
    out.count = samples.size();
    const auto column = [&](auto pick) {
        std::vector<float> values;
        values.reserve(samples.size());
        for (const Sample& s : samples)
            values.push_back(pick(s));
        return stage(std::move(values));
    };
    out.total = column([](const Sample& s) { return s.total; });
    out.host_wait = column([](const Sample& s) { return s.host_wait; });
    out.host_send = column([](const Sample& s) { return s.host_send; });
    out.network = column([](const Sample& s) { return s.network; });
    out.decode = column([](const Sample& s) { return s.decode; });
    out.queue = column([](const Sample& s) { return s.queue; });
    out.display = column([](const Sample& s) { return s.display; });
    out.slack = column([](const Sample& s) { return s.slack(); });
    return out;
}

std::string formatInputLatency(const InputLatency::Summary& s) {
    const auto part = [](const char* name, const InputLatency::Stage& st) {
        char text[64];
        std::snprintf(text, sizeof text, " %s=%.1f/%.1f/%.1f", name, st.mean, st.median, st.p95);
        return std::string(text);
    };
    return "cmd_to_screen_floor(mean/median/p95 ms, n=" + std::to_string(s.count) + "):" +
           part("total", s.total) + part("host_wait", s.host_wait) + part("host_send", s.host_send) +
           part("network", s.network) + part("decode", s.decode) + part("queue", s.queue) +
           part("display", s.display) + part("slack", s.slack);
}
