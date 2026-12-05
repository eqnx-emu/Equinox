#include "BitrateAdapter.hpp"
#include "DebugMode.hpp"
#include "client.h"
#include "errors.h"
#include <borealis.hpp>

#ifdef __SWITCH__
#include <switch.h>
#endif

BitrateAdapter::BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps)
    : address(std::move(address)), httpsPort(httpsPort), control(ceilingKbps, floorKbps),
      applied(ceilingKbps), thread(&BitrateAdapter::run, this) {}

BitrateAdapter::~BitrateAdapter() {
    {
        std::lock_guard<std::mutex> guard(lock);
        stopping = true;
    }
    wake.notify_all();
    thread.join();
}

void BitrateAdapter::second(double lossPct, uint32_t rttMs) {
    const int next = control.second(lossPct, rttMs);
    if (next == 0)
        return;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (unsupported)
            return;
        wanted = next;
    }
    wake.notify_all();
}

void BitrateAdapter::run() {
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3C);
#endif
    for (;;) {
        int kbps;
        {
            std::unique_lock<std::mutex> guard(lock);
            wake.wait(guard, [this] { return stopping || wanted != 0; });
            if (stopping)
                return;
            kbps = wanted;
            wanted = 0;
        }
        int answer = 0;
        const int result = gs_set_bitrate(address, httpsPort, kbps, &answer);
        if (result == GS_OK && answer > 0) {
            DebugMode::instance().event("bitrate", std::to_string(applied.exchange(answer)) + " > " +
                                                       std::to_string(answer) + " kbps");
        } else if (result == GS_NOT_SUPPORTED) {
            std::lock_guard<std::mutex> guard(lock);
            unsupported = true;  // Sunshine or an older Solstice
        } else {
            brls::Logger::debug("Bitrate: {} kbps not applied: {}", kbps, gs_error());
        }
    }
}
