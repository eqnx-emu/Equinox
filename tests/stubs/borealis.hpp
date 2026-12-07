// What torrent_service.cpp uses of Borealis, for the host tests: brls::sync
// only queues, and the test runs the queue as the UI thread would.
#pragma once

#include <functional>
#include <mutex>
#include <vector>

namespace brls {

struct SyncQueue {
    std::mutex mutex;
    std::vector<std::function<void()>> pending;
};

inline SyncQueue& syncQueue() {
    static SyncQueue queue;
    return queue;
}

inline void sync(std::function<void()> work) {
    SyncQueue& queue = syncQueue();
    std::lock_guard<std::mutex> lock(queue.mutex);
    queue.pending.push_back(std::move(work));
}

inline void runSync() {
    SyncQueue& queue = syncQueue();
    std::vector<std::function<void()>> pending;
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        pending.swap(queue.pending);
    }
    for (const auto& work : pending) work();
}

struct Logger {
    template <typename... Args> static void debug(Args&&...) {}
    template <typename... Args> static void info(Args&&...) {}
    template <typename... Args> static void warning(Args&&...) {}
    template <typename... Args> static void error(Args&&...) {}
};

}  // namespace brls
