#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

// Raises the CPU and GPU through sys-clk while a stream runs, when the user
// turns it on. sys-clk keeps an override until someone removes it, so a file
// marks ours: the next start removes one that a crash left behind.
namespace streamclock {

// The top of the stock tables: CPU 1785 MHz, GPU 921.6 MHz (docked).
// sys-clk rounds to its table and caps the GPU in handheld mode.
constexpr uint32_t kCpuHz = 1785000000;
constexpr uint32_t kGpuHz = 921600000;

struct State {
    bool enabled = false;       // sys-clk is managing the clocks
    bool titleProfile = false;  // the user set clocks for the running title
    uint32_t cpuOverride = 0;
    uint32_t gpuOverride = 0;
};

class Backend {
  public:
    virtual ~Backend() = default;
    // Nothing when sys-clk is not installed or does not answer.
    virtual std::optional<State> read() = 0;
    // 0 removes the override of that module.
    virtual bool setOverride(uint32_t cpuHz, uint32_t gpuHz) = 0;
};

class StreamClock {
  public:
    StreamClock(Backend& backend, std::string marker)
        : backend(backend), marker(std::move(marker)) {}

    bool available() { return backend.read().has_value(); }

    // At app start: removes what a crash left of our override.
    void recover() {
        if (!marked())
            return;
        if (std::optional<State> s = backend.read())
            giveBack(*s);
        unmark();
    }

    // At stream start. Leaves the clocks alone when the user set clocks of
    // their own: a profile for the running title or an override.
    bool begin(bool wanted) {
        if (applied || !wanted)
            return false;
        std::optional<State> s = backend.read();
        if (!s || !s->enabled || s->titleProfile || s->cpuOverride || s->gpuOverride)
            return false;
        if (!mark())
            return false;
        if (!backend.setOverride(kCpuHz, kGpuHz)) {
            backend.setOverride(0, 0);
            unmark();
            return false;
        }
        applied = true;
        return true;
    }

    // At stream end, on error, and at app exit; does nothing when not applied.
    void end() {
        resumeOnFocus = false;
        release();
    }

    // HOME, the Album or sleep take the screen from the stream: the clocks go
    // back while away and come up again on return.
    void windowFocus(bool focused, bool wanted) {
        if (!focused) {
            if (applied) {
                release();
                resumeOnFocus = true;
            }
            return;
        }
        if (resumeOnFocus) {
            resumeOnFocus = false;
            begin(wanted);
        }
    }

    bool active() const { return applied; }

  private:
    // Unread, the marker stays for recover() to decide.
    void release() {
        if (!applied)
            return;
        applied = false;
        std::optional<State> s = backend.read();
        if (!s)
            return;
        giveBack(*s);
        unmark();
    }

    // Each module whose override is still ours goes back to 0; one the user
    // changed in the sys-clk overlay meanwhile keeps the user's value.
    void giveBack(const State& s) {
        const uint32_t cpu = s.cpuOverride == kCpuHz ? 0 : s.cpuOverride;
        const uint32_t gpu = s.gpuOverride == kGpuHz ? 0 : s.gpuOverride;
        if (cpu != s.cpuOverride || gpu != s.gpuOverride)
            backend.setOverride(cpu, gpu);
    }

    bool marked() const {
        FILE* f = std::fopen(marker.c_str(), "rb");
        if (f)
            std::fclose(f);
        return f != nullptr;
    }
    bool mark() const {
        FILE* f = std::fopen(marker.c_str(), "wb");
        if (!f)
            return false;
        return std::fclose(f) == 0;
    }
    void unmark() const { std::remove(marker.c_str()); }

    Backend& backend;
    std::string marker;
    bool applied = false;
    bool resumeOnFocus = false;
};

// The app's instance, over sys-clk on the Switch and over nothing elsewhere.
StreamClock& instance();

}  // namespace streamclock
