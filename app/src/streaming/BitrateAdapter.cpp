#include "BitrateAdapter.hpp"
#include "DebugMode.hpp"
#include "client.h"
#include "errors.h"
#include <borealis.hpp>

#ifdef __SWITCH__
#include <switch.h>
#endif

std::mutex BitrateAdapter::lock;
std::condition_variable BitrateAdapter::wake;
std::shared_ptr<BitrateAdapter::Shared> BitrateAdapter::serving;
bool BitrateAdapter::stopping = false;
std::thread BitrateAdapter::thread;

static uint64_t pack(int asked, int applied) {
    return uint64_t(uint32_t(asked)) << 32 | uint32_t(applied);
}

BitrateAdapter::BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps)
    : control(ceilingKbps, floorKbps),
      shared(std::make_shared<Shared>(std::move(address), httpsPort, ceilingKbps)) {
    std::lock_guard<std::mutex> guard(lock);
    serving = shared;
    if (!thread.joinable() && !stopping)
        thread = std::thread(run);
}

BitrateAdapter::~BitrateAdapter() {
    shared->cancel = true;
    std::lock_guard<std::mutex> guard(lock);
    if (serving == shared)
        serving.reset();
}

void BitrateAdapter::second(double lossPct, uint32_t rttMs) {
    if (const uint64_t answer = shared->answer.exchange(0))
        control.answered(int(answer >> 32), int(uint32_t(answer)));
    const int next = control.second(lossPct, rttMs);
    if (next == 0)
        return;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (shared->unsupported)
            return;
        shared->wanted = next;
    }
    wake.notify_all();
}

void BitrateAdapter::shutdown() {
    {
        std::lock_guard<std::mutex> guard(lock);
        stopping = true;
        if (serving)
            serving->cancel = true;
    }
    wake.notify_all();
    if (thread.joinable())
        thread.join();
}

void BitrateAdapter::run() {
#ifdef __SWITCH__
    // The lowest priority hbloader allows. 0x3C was refused, so the thread
    // kept the priority of its creator, the UI's 0x20; it only sleeps and
    // waits on HTTP, so it can run after everything else.
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
#endif
    for (;;) {
        std::shared_ptr<Shared> s;
        int kbps;
        {
            std::unique_lock<std::mutex> guard(lock);
            wake.wait(guard, [] { return stopping || (serving && serving->wanted != 0); });
            if (stopping)
                return;
            s = serving;
            kbps = s->wanted;
            s->wanted = 0;
        }
        int answer = 0;
        const int result = gs_set_bitrate(s->address, s->httpsPort, kbps, &answer, &s->cancel);
        if (s->cancel)
            continue;
        if (result == GS_OK && answer > 0) {
            s->answer = pack(kbps, answer);
            if (const int before = s->applied.exchange(answer); before != answer)
                DebugMode::instance().event("bitrate", std::to_string(before) + " > " + std::to_string(answer) + " kbps");
        } else if (result == GS_NOT_SUPPORTED) {
            std::lock_guard<std::mutex> guard(lock);
            s->unsupported = true;  // Sunshine, an older Solstice or an encoder that can't change live
        } else {
            s->answer = pack(0, s->applied);
            brls::Logger::debug("Bitrate: {} kbps not applied: {}", kbps, gs_error());
        }
    }
}
