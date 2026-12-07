//
//  perf_log.hpp
//  Equinox
//
//  A few lines every 5 s of how the app is doing: the frames, the memory,
//  the torrent, the installer and the library. On only when the file
//  perf.on is in the data folder (sdmc:/equinox/perf.on on the console) when
//  the app starts; the lines go to the log (nxlink) and to perf.log next to
//  it, written anew at each start. Off, every measured place costs the test of one int.
//

#pragma once

#include "../src/torrent/core/util.h"

#include <cstdint>

namespace perflog {

// Reads the switch. Before any other thread starts.
void start();
// Once a frame, on the UI thread: counts the frame and writes the lines when
// their time comes.
void frame();

// The time from here to the end of the scope, added to `counter` (PERF_*).
class Scope {
  public:
    explicit Scope(int counter, uint64_t bytes = 0)
        : counter_(counter), bytes_(bytes), at_(perf_on ? now_us() : 0) {}
    ~Scope() {
        if (at_)
            perf_add(counter_, now_us() - at_, bytes_);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    int counter_;
    uint64_t bytes_;
    uint64_t at_;
};

}  // namespace perflog
