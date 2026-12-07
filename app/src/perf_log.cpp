//
//  perf_log.cpp
//  Equinox
//

#include "perf_log.hpp"

#include "emu/DataRoot.hpp"
#include "install_service.hpp"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#if defined(PLATFORM_SWITCH)
#include <malloc.h>
#include <switch.h>
#elif defined(_WIN32)
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace perflog {

namespace {

constexpr uint64_t kEveryUs = 5000000;
constexpr double kSlowMs = 33.0;

FILE* file = nullptr;
uint64_t startedAt = 0, lastFrame = 0, lastLine = 0;
std::vector<float> frames;  // ms, since the last lines

double ms(uint64_t us) { return static_cast<double>(us) / 1000.0; }
double mb(uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

double average(const perf_counter_t& c) { return c.count ? ms(c.total_us) / static_cast<double>(c.count) : 0; }

std::string format(const char* pattern, ...) {
    char text[320];
    va_list args;
    va_start(args, pattern);
    std::vsnprintf(text, sizeof text, pattern, args);
    va_end(args);
    return text;
}

double percentile(std::vector<float>& sorted, double p) {
    if (sorted.empty())
        return 0;
    const size_t at = std::min(sorted.size() - 1, static_cast<size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5));
    return sorted[at];
}

// "used 312 MB free 2908 MB heap 140 MB": what the system and malloc say.
std::string memory() {
#if defined(PLATFORM_SWITCH)
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    // The heap is taken whole at start: what malloc says is the use.
    const struct mallinfo heap = mallinfo();
    return format("heap used %.0f MB free %.0f MB of %.0f MB | process %.0f/%.0f MB", mb(static_cast<size_t>(heap.uordblks)),
                  mb(static_cast<size_t>(heap.fordblks)), mb(static_cast<size_t>(heap.arena)), mb(used), mb(total));
#elif defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
        return "ram -";
    return format("ram used %.0f MB peak %.0f MB", mb(counters.WorkingSetSize), mb(counters.PeakWorkingSetSize));
#else
    return "ram -";
#endif
}

void write(const std::string& line) {
    brls::Logger::info("{}", line);
    if (file) {
        std::fputs(line.c_str(), file);
        std::fputc('\n', file);
        std::fflush(file);
    }
}

void lines(uint64_t now) {
    const double seconds = static_cast<double>(now - lastLine) / 1e6;
    const unsigned at = static_cast<unsigned>((now - startedAt) / 1000000);
    lastLine = now;

    std::vector<float> sorted = frames;
    std::sort(sorted.begin(), sorted.end());
    const size_t slow = static_cast<size_t>(std::count_if(sorted.begin(), sorted.end(), [](float f) { return f > kSlowMs; }));
    write(format("perf %us frame %.1f/%.1f/%.1f ms (p50/p95/max) slow %zu/%zu | ", at, percentile(sorted, 0.5),
                 percentile(sorted, 0.95), sorted.empty() ? 0.0 : sorted.back(), slow, sorted.size()) +
          memory());
    frames.clear();

    const perf_counter_t tick = perf_take(PERF_TORRENT_TICK), written = perf_take(PERF_STORAGE_WRITE),
                         flush = perf_take(PERF_STORAGE_FLUSH), queue = perf_take(PERF_HASH_QUEUE),
                         wait = perf_take(PERF_HASH_WAIT);
    if (tick.count > 0) {
        uint64_t engine = 0;
        for (const TorrentStatus& torrent : TorrentService::instance().snapshot())
            engine += torrent.downBps;
        write(format("perf %us torrent %.1f MB/s written (%.1f MB/s engine) tick %.2f/%.1f ms x%llu | hash queue "
                     "%.1f/%llu wait %.0f ms | fwrite %.0f ms %.2f ms/MB max %.1f ms | fflush %.0f ms x%llu",
                     at, mb(written.bytes) / seconds, mb(engine), average(tick), ms(tick.max_us),
                     static_cast<unsigned long long>(tick.count),
                     queue.count ? static_cast<double>(queue.total_us) / static_cast<double>(queue.count) : 0.0,
                     static_cast<unsigned long long>(queue.max_us), ms(wait.total_us), ms(written.total_us),
                     written.bytes ? ms(written.total_us) / mb(written.bytes) : 0.0, ms(written.max_us),
                     ms(flush.total_us), static_cast<unsigned long long>(flush.count)));
    }

    const perf_counter_t read = perf_take(PERF_INSTALL_READ), decode = perf_take(PERF_INSTALL_DECODE),
                         store = perf_take(PERF_INSTALL_WRITE);
    if (read.count > 0) {
        const double busy = ms(read.total_us + decode.total_us + store.total_us);
        const double per = mb(read.bytes);
        const auto share = [busy](const perf_counter_t& c) { return busy > 0 ? 100.0 * ms(c.total_us) / busy : 0.0; };
        write(format("perf %us install %.1f MB/s in | read %.0f%% decode %.0f%% backend %.0f%% | per MB in: read %.2f "
                     "decode %.2f backend %.2f ms | out %.1f MB",
                     at, per / seconds, share(read), share(decode), share(store), per > 0 ? ms(read.total_us) / per : 0,
                     per > 0 ? ms(decode.total_us) / per : 0, per > 0 ? ms(store.total_us) / per : 0, mb(store.bytes)));
    }

    const perf_counter_t remark = perf_take(PERF_LIBRARY_REMARK), arrange = perf_take(PERF_LIBRARY_ARRANGE),
                         fill = perf_take(PERF_LIBRARY_FILL), covers = perf_take(PERF_LIBRARY_COVERS),
                         draw = perf_take(PERF_LIBRARY_DRAW);
    const perf_counter_t held = perf_take(PERF_STREAM_HELD), full = perf_take(PERF_STREAM_FULL),
                         starved = perf_take(PERF_STREAM_STARVED);
    if (held.count + full.count + starved.count > 0)
        write(format("perf %us stream held max %.1f MB | engine held back x%llu %.0f ms | installer waited x%llu %.0f ms",
                     at, mb(held.max_us), static_cast<unsigned long long>(full.count), ms(full.total_us),
                     static_cast<unsigned long long>(starved.count), ms(starved.total_us)));
    if (remark.count + arrange.count + fill.count + covers.count + draw.count > 0)
        write(format("perf %us library draw (with remark) %.3f/%.1f ms x%llu | remark %.2f/%.1f ms x%llu | arrange %.2f/%.1f ms "
                     "x%llu | fill %.2f/%.1f ms x%llu | covers %llu pages %.0f ms each",
                     at, average(draw), ms(draw.max_us), static_cast<unsigned long long>(draw.count), average(remark),
                     ms(remark.max_us), static_cast<unsigned long long>(remark.count),
                     average(arrange), ms(arrange.max_us), static_cast<unsigned long long>(arrange.count),
                     average(fill), ms(fill.max_us), static_cast<unsigned long long>(fill.count),
                     static_cast<unsigned long long>(covers.count), average(covers)));
}

}  // namespace

void start() {
    const std::string folder = emu::kDataRoot;
    FILE* flag = std::fopen((folder + "/perf.on").c_str(), "rb");
    if (!flag)
        return;
    std::fclose(flag);
    perf_on = 1;
    file = std::fopen((folder + "/perf.log").c_str(), "wb");
    frames.reserve(512);
    startedAt = lastLine = now_us();
    write("perf on: one line a section every 5 s (frame p50/p95/max in ms, slow = over 33 ms)");
}

void frame() {
    if (!perf_on)
        return;
    const uint64_t now = now_us();
    if (lastFrame)
        frames.push_back(static_cast<float>(ms(now - lastFrame)));
    lastFrame = now;
    if (now - lastLine >= kEveryUs) {
        lines(now);
        lastFrame = now_us();
    }
}

}  // namespace perflog
