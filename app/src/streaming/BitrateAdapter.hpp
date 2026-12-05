#pragma once

#include "BitrateControl.hpp"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

// Adjusts the bitrate of a running stream to the network (a per-PC option).
// The UI thread hands it each second of the stream; a low-priority thread asks
// Solstice for the new bitrate, once per change, without retrying.
class BitrateAdapter {
  public:
    BitrateAdapter(std::string address, unsigned short httpsPort, int ceilingKbps, int floorKbps);
    ~BitrateAdapter();

    void second(double lossPct, uint32_t rttMs);
    // What the host encodes at, as far as it answered.
    int kbps() const { return applied; }

  private:
    void run();

    const std::string address;
    const unsigned short httpsPort;
    BitrateControl control;
    std::atomic<int> applied;
    // The host's answer and what it was asked, for the UI thread's control.
    std::atomic<int> answerAsked{0}, answerKbps{0};
    std::atomic<bool> cancel{false};  // aborts a request under way at the end
    std::mutex lock;
    std::condition_variable wake;
    int wanted = 0;
    bool stopping = false;
    bool unsupported = false;
    std::thread thread;
};
