#include "StreamClock.hpp"

#include "Settings.hpp"

#ifdef __SWITCH__
#include <switch.h>

#include "../switch/sysclk.h"
#endif

namespace streamclock {
namespace {

class SysClkBackend : public Backend {
  public:
    std::optional<State> read() override {
#ifdef __SWITCH__
        Service srv;
        if (!open(srv))
            return std::nullopt;
        SysClkContext context{};
        u8 profiles = 0;
        const bool ok = R_SUCCEEDED(sysclkIpcGetCurrentContext(&srv, &context)) &&
                        R_SUCCEEDED(sysclkIpcGetProfileCount(&srv, context.applicationId, &profiles));
        serviceClose(&srv);
        if (!ok)
            return std::nullopt;
        State s;
        s.enabled = context.enabled != 0;
        s.titleProfile = profiles > 0;
        s.cpuOverride = context.overrideFreqs[SysClkModule_CPU];
        s.gpuOverride = context.overrideFreqs[SysClkModule_GPU];
        return s;
#else
        return std::nullopt;
#endif
    }

    bool setOverride(uint32_t cpuHz, uint32_t gpuHz) override {
#ifdef __SWITCH__
        Service srv;
        if (!open(srv))
            return false;
        const bool ok = R_SUCCEEDED(sysclkIpcSetOverride(&srv, SysClkModule_CPU, cpuHz)) &&
                        R_SUCCEEDED(sysclkIpcSetOverride(&srv, SysClkModule_GPU, gpuHz));
        serviceClose(&srv);
        return ok;
#else
        (void)cpuHz;
        (void)gpuHz;
        return false;
#endif
    }

  private:
#ifdef __SWITCH__
    // Older sys-clk speaks another layout; it counts as missing.
    static bool open(Service& srv) {
        if (!sysclkIpcRunning() || R_FAILED(smGetService(&srv, SYSCLK_IPC_SERVICE_NAME)))
            return false;
        u32 version = 0;
        if (R_FAILED(sysclkIpcGetAPIVersion(&srv, &version)) || version != SYSCLK_IPC_API_VERSION) {
            serviceClose(&srv);
            return false;
        }
        return true;
    }
#endif
};

}  // namespace

StreamClock& instance() {
    static SysClkBackend backend;
    static StreamClock clock(backend, Settings::instance().working_dir() + "/sysclk_override");
    return clock;
}

}  // namespace streamclock
