#pragma once

#include "BitrateControl.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

// Adjusts the bitrate of a running stream to the network (a per-PC option).
// The UI thread hands it each second of the stream; a low-priority thread asks
// Solstice for the new bitrate, once per change, without retrying.
class BitrateAdapter {
  public:
    BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps);
    // Doesn't wait for a request under way: the thread ends on its own.
    ~BitrateAdapter();

    void second(double lossPct, uint32_t rttMs);
    // What the host encodes at, as far as it answered.
    int kbps() const { return shared->applied; }

  private:
    // What the thread uses, kept alive by it until its last request ends.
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
        std::mutex lock;
        std::condition_variable wake;
        int wanted = 0;
        bool stopping = false;
        bool unsupported = false;
    };
    static void run(std::shared_ptr<Shared> shared);

    BitrateControl control;
    std::shared_ptr<Shared> shared;
};
