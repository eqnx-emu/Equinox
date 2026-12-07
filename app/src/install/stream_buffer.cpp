// See stream_buffer.hpp: after PiPEnx's PackageCoordinator (GPL-3.0).

#include "stream_buffer.hpp"

#include "../torrent/core/util.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>

namespace pkg {

StreamBuffer::StreamBuffer(std::vector<Package> packages, uint64_t limit)
    : packages_(std::move(packages)), limit_(limit) {
    uint64_t at = 0;
    for (const Package& package : packages_) {
        bases_.push_back(at);
        at += package.size;
    }
}

int StreamBuffer::indexOf(uint32_t file) const {
    for (size_t i = 0; i < packages_.size(); i++)
        if (packages_[i].file == file) return static_cast<int>(i);
    return -1;
}

void StreamBuffer::begin(size_t index, uint64_t offset) {
    std::lock_guard<std::mutex> lock(mutex_);
    index_ = std::min(index, packages_.size());
    const uint64_t next = index_ < packages_.size() ? base(index_) + std::min(offset, packages_[index_].size) : 0;
    if (!begun_ || next != next_) starts_++;
    next_ = next;
    // What is held before that point is not wanted any more.
    while (!held_.empty() && held_.begin()->first + held_.begin()->second.size() <= next_) {
        heldBytes_ -= held_.begin()->second.size();
        held_.erase(held_.begin());
    }
    begun_ = true;
    came_.notify_all();
}

void StreamBuffer::end() {
    std::lock_guard<std::mutex> lock(mutex_);
    begun_ = false;
    waiting_ = false;
}

StreamBuffer::Read StreamBuffer::read(size_t index, uint64_t offset, uint8_t* out, size_t size,
                                      const std::function<bool()>& stop) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (index >= packages_.size() || offset + size > packages_[index].size) {
        error_ = "the installer asked past a package";
        return Read::Failed;
    }
    const uint64_t at = base(index) + offset;
    if (!begun_ || index != index_ || at != next_) {
        error_ = "the installer asked out of order";
        return Read::Failed;
    }
    // Contiguous from `at`: chunks are trimmed as they are read, so the first starts there.
    const auto ready = [&] {
        uint64_t end = at;
        for (auto it = held_.begin(); it != held_.end() && it->first <= end && end < at + size; ++it)
            end = std::max<uint64_t>(end, it->first + it->second.size());
        return end >= at + size;
    };
    const uint64_t waitedFrom = perf_on && error_.empty() && !ready() ? now_us() : 0;
    while (error_.empty() && !ready()) {
        if (parked_) {
            waiting_ = false;
            return Read::Stopped;
        }
        waiting_ = true;
        came_.wait_for(lock, std::chrono::milliseconds(100));
        if (!error_.empty() || ready()) break;
        lock.unlock();
        const bool stopped = stop && stop();
        lock.lock();
        if (stopped) {
            waiting_ = false;
            return Read::Stopped;
        }
    }
    waiting_ = false;
    if (waitedFrom) perf_add(PERF_STREAM_STARVED, now_us() - waitedFrom, 0);
    if (!error_.empty()) return Read::Failed;
    size_t copied = 0;
    while (copied < size) {
        auto it = held_.begin();
        const uint64_t skip = at + copied - it->first;
        const size_t take = static_cast<size_t>(std::min<uint64_t>(it->second.size() - skip, size - copied));
        std::memcpy(out + copied, it->second.data() + skip, take);
        copied += take;
        if (skip + take == it->second.size()) {
            heldBytes_ -= it->second.size();
            held_.erase(it);
        }
    }
    // The rest of a chunk read in part stays, its read part with it: freed with the chunk.
    next_ = at + size;
    return Read::Ok;
}

bool StreamBuffer::put(uint32_t file, uint64_t offset, const uint8_t* data, size_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!error_.empty()) return false;
    const int index = indexOf(file);
    if (index < 0 || offset + size > packages_[index].size) {
        error_ = "a piece outside the packages reached the installer";
        return false;
    }
    uint64_t from = base(index) + offset;
    const uint64_t to = from + size;
    from = std::max(from, next_);  // read already
    // Only the gaps between what is held: a piece asked again after a restart
    // may overlap what is still here.
    while (from < to) {
        auto after = held_.upper_bound(from);
        if (after != held_.begin()) {
            const auto before = std::prev(after);
            const uint64_t end = before->first + before->second.size();
            if (end > from) {
                from = end;
                continue;
            }
        }
        const uint64_t stop = after != held_.end() ? std::min(to, after->first) : to;
        if (stop > from) {
            const uint8_t* start = data + (from - (base(index) + offset));
            held_.emplace(from, std::vector<uint8_t>(start, start + (stop - from)));
            heldBytes_ += stop - from;
        }
        from = stop;
    }
    most_ = std::max(most_, heldBytes_);
    if (perf_on) perf_add(PERF_STREAM_HELD, heldBytes_, size);
    came_.notify_all();
    return true;
}

uint64_t StreamBuffer::at(uint32_t file, uint64_t offset) const {
    const int index = indexOf(file);
    return index < 0 ? UINT64_MAX : base(index) + offset;
}

bool StreamBuffer::wants(uint64_t from, uint64_t to) const {
    std::lock_guard<std::mutex> lock(mutex_);
    // A chunk read in part is kept whole until it is all read.
    const uint64_t kept = held_.empty() ? next_ : std::min(next_, held_.begin()->first);
    const bool room = from <= next_ || to <= kept + limit_;
    if (perf_on && room == (fullSince_ != 0)) {
        if (room) perf_add(PERF_STREAM_FULL, now_us() - fullSince_, 0);
        fullSince_ = room ? 0 : now_us();
    }
    return error_.empty() && begun_ && to > next_ && room;
}

void StreamBuffer::dropHeld() {
    std::lock_guard<std::mutex> lock(mutex_);
    held_.clear();
    heldBytes_ = 0;
}

StreamBuffer::Start StreamBuffer::reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    held_.clear();
    heldBytes_ = 0;
    Start start;
    start.package = index_;
    start.position = index_ < packages_.size() ? next_ - base(index_) : 0;
    start.starts = starts_;
    return start;
}

void StreamBuffer::park(bool parked) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (parked_ == parked) return;
    parked_ = parked;
    came_.notify_all();
}

bool StreamBuffer::parked() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return parked_;
}

void StreamBuffer::abort(const std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (error_.empty()) error_ = why.empty() ? "stopped" : why;
    came_.notify_all();
}

std::string StreamBuffer::error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

bool StreamBuffer::begun() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return begun_;
}

size_t StreamBuffer::package() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return index_;
}

uint32_t StreamBuffer::starts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return starts_;
}

uint64_t StreamBuffer::position() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return index_ < packages_.size() ? next_ - base(index_) : 0;
}

bool StreamBuffer::waiting() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiting_;
}

uint64_t StreamBuffer::held() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return heldBytes_;
}

uint64_t StreamBuffer::most() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return most_;
}

}  // namespace pkg
