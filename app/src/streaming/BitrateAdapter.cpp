#include "BitrateAdapter.hpp"
#include "DebugMode.hpp"
#include "client.h"
#include "errors.h"
#include <borealis.hpp>
#include <thread>

#ifdef __SWITCH__
#include <switch.h>
#endif

static uint64_t pack(int asked, int applied) {
    return uint64_t(uint32_t(asked)) << 32 | uint32_t(applied);
}

BitrateAdapter::BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps)
    : control(ceilingKbps, floorKbps),
      shared(std::make_shared<Shared>(std::move(address), httpsPort, ceilingKbps)) {
    std::thread(run, shared).detach();
}

BitrateAdapter::~BitrateAdapter() {
    {
        std::lock_guard<std::mutex> guard(shared->lock);
        shared->stopping = true;
    }
    shared->cancel = true;
    shared->wake.notify_all();
}

void BitrateAdapter::second(double lossPct, uint32_t rttMs) {
    if (const uint64_t answer = shared->answer.exchange(0))
        control.answered(int(answer >> 32), int(uint32_t(answer)));
    const int next = control.second(lossPct, rttMs);
    if (next == 0)
        return;
    {
        std::lock_guard<std::mutex> guard(shared->lock);
        if (shared->unsupported)
            return;
        shared->wanted = next;
    }
    shared->wake.notify_all();
}

void BitrateAdapter::run(std::shared_ptr<Shared> shared) {
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3C);
#endif
    for (;;) {
        int kbps;
        {
            std::unique_lock<std::mutex> guard(shared->lock);
            shared->wake.wait(guard, [&] { return shared->stopping || shared->wanted != 0; });
            if (shared->stopping)
                return;
            kbps = shared->wanted;
            shared->wanted = 0;
        }
        int answer = 0;
        const int result = gs_set_bitrate(shared->address, shared->httpsPort, kbps, &answer, &shared->cancel);
        if (shared->cancel)
            return;
        if (result == GS_OK && answer > 0) {
            shared->answer = pack(kbps, answer);
            if (const int before = shared->applied.exchange(answer); before != answer)
                DebugMode::instance().event("bitrate", std::to_string(before) + " > " + std::to_string(answer) + " kbps");
        } else if (result == GS_NOT_SUPPORTED) {
            std::lock_guard<std::mutex> guard(shared->lock);
            shared->unsupported = true;  // Sunshine, an older Solstice or an encoder that can't change live
        } else {
            shared->answer = pack(0, shared->applied);
            brls::Logger::debug("Bitrate: {} kbps not applied: {}", kbps, gs_error());
        }
    }
}
