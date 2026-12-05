#pragma once

#include "BitrateControl.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// Adjusts the bitrate of a running stream to the network (a per-PC option).
// The UI thread hands it each second of the stream; a low-priority thread asks
// Solstice for the new bitrate, once per change, without retrying.
class BitrateAdapter {
  public:
    BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps);
    // Doesn't wait for a request under way: it is cancelled.
    ~BitrateAdapter();

    void second(double lossPct, uint32_t rttMs);
    // What the host encodes at, as far as it answered.
    int kbps() const { return shared->applied; }

    // Ends the request thread before the app exits.
    static void shutdown();

  private:
    // What a request uses, kept alive by the thread until it ends.
    struct Shared {
        Shared(std::string address, unsigned short httpsPort, int kbps)
            : address(std::move(address)), httpsPort(httpsPort), applied(kbps) {}
        const std::string address;
        const unsigned short httpsPort;
        std::atomic<int> applied;
        // asked << 32 | applied, for the UI thread's control; asked is 0 when
        // the request failed. 0 when there is nothing new.
        std::atomic<uint64_t> answer{0};
        std::atomic<bool> cancel{false};
        int wanted = 0;            // under `lock`
        bool unsupported = false;  // under `lock`
    };
    static void run();

    BitrateControl control;
    std::shared_ptr<Shared> shared;

    // One thread for the app's lifetime: libnx can't detach one, and a join
    // at the end of each stream could wait on DNS on the UI thread.
    static std::mutex lock;
    static std::condition_variable wake;
    static std::shared_ptr<Shared> serving;
    static bool stopping;
    static std::thread thread;
};
