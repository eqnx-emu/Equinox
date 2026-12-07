// Install while downloading: the bytes of a torrent's packages, from the
// engine's verified pieces to the installer, in memory only.
//
// After PiPEnx's PackageCoordinator (https://github.com/i3sey/pipensx, commit
// 5f1bcae, GPL-3.0: src/app/package_coordinator.hpp): the packages in install
// order, a reorder buffer filled by the storage sink, the installer reading
// them strictly in order, and the engine asking only for what fits in a byte
// budget past the installer. Written again for Equinox, cut to one torrent at a
// time from a steady seed: no worker of its own (the install service reads),
// no adaptive window, request gate throttle, pacer or budget arbiter.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace pkg {

class StreamBuffer {
  public:
    struct Package {
        uint32_t file = 0;  // its index in the torrent
        uint64_t size = 0;
    };
    enum class Read { Ok, Stopped, Failed };

    // `packages` in install order; `limit`: the bytes that may be held, or asked
    // for, past the byte the installer needs next.
    StreamBuffer(std::vector<Package> packages, uint64_t limit);

    // The installer, before it reads package `index`: it goes on from `offset`
    // (its journal's point, or 0). The engine opens only after this.
    void begin(size_t index, uint64_t offset);
    // The installer stopped (suspended or closing): the engine waits for the
    // next begin().
    void end();
    // `size` bytes of package `index` at `offset`, the next the installer
    // needs. Waits for them until `stop` says so (checked every 100 ms).
    Read read(size_t index, uint64_t offset, uint8_t* out, size_t size, const std::function<bool()>& stop);

    // The engine (its thread). What a verified piece holds of `file` at
    // `offset`. Never waits. False after abort().
    bool put(uint32_t file, uint64_t offset, const uint8_t* data, size_t size);
    // Where the byte of `file` at `offset` is in all the packages' bytes, in
    // install order; UINT64_MAX when `file` is not a package.
    uint64_t at(uint32_t file, uint64_t offset) const;
    // Whether a piece whose package bytes start at `from` (a position of at())
    // and end at `to` may be asked for now: some are past the installer, and
    // all fit in the limit counted from the first byte still kept, or it holds
    // the byte the installer needs next. So no more than `limit` is held, but
    // for the part of a piece that crosses into a package installed later.
    bool wants(uint64_t from, uint64_t to) const;
    // The engine opens again: what was held is dropped and asked for again.
    void dropHeld();
    // dropHeld(), and where the installer stands, under one lock: a begin()
    // between the reads cannot be missed.
    struct Start {
        size_t package = 0;
        uint64_t position = 0;
        uint32_t starts = 0;
    };
    Start reopen();

    // The download stopped (paused or failed): the installer parks at its
    // journal instead of waiting, and goes on once this is false again.
    void park(bool parked);
    bool parked() const;

    // Either side gives up; the other sees it at its next call.
    void abort(const std::string& why);
    std::string error() const;

    bool begun() const;
    // Counts the begin()s that did not go on from where the installer was: the
    // engine opens again after each, from that point.
    uint32_t starts() const;
    // Where the installer stands: the package it reads, and the next byte of it.
    size_t package() const;
    uint64_t position() const;
    // The package of torrent file `file`, or -1.
    int indexOf(uint32_t file) const;
    const std::vector<Package>& packages() const { return packages_; }
    bool waiting() const;   // the installer waits for bytes
    uint64_t held() const;  // in memory now
    uint64_t most() const;  // the most held at once
    uint64_t limit() const { return limit_; }

  private:
    uint64_t base(size_t index) const { return bases_[index]; }  // of the package, in all the packages' bytes

    const std::vector<Package> packages_;
    std::vector<uint64_t> bases_;
    const uint64_t limit_;
    mutable std::mutex mutex_;
    std::condition_variable came_;
    std::map<uint64_t, std::vector<uint8_t>> held_;  // by position in all the packages' bytes
    uint64_t heldBytes_ = 0, most_ = 0;
    uint64_t next_ = 0;  // the position the installer needs next
    size_t index_ = 0;
    uint32_t starts_ = 0;
    // For the performance log: since when the engine is held back, 0 if not.
    mutable uint64_t fullSince_ = 0;
    bool begun_ = false, waiting_ = false, parked_ = false;
    std::string error_;
};

}  // namespace pkg
