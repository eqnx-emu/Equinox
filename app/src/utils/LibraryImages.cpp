//
//  LibraryImages.cpp
//  Equinox
//

#include "LibraryImages.hpp"

#include <utility>

namespace library {

const char* nameOf(ImagePriority priority) {
    switch (priority) {
        case ImagePriority::Ahead: return "ahead";
        case ImagePriority::Page: return "page";
        case ImagePriority::Now: return "now";
    }
    return "?";
}

ImageQueue::ImageQueue(size_t workers, size_t forNow) {
    if (workers == 0) workers = 1;
    // At least one takes anything.
    if (forNow >= workers) forNow = workers - 1;
    workers_.reserve(workers);
    for (size_t i = 0; i < workers; i++) workers_.emplace_back([this, nowOnly = i < forNow] { run(nowOnly); });
    for (size_t i = 0; i < forNow; i++) reserved_.push_back(workers_[i].get_id());
}

ImageQueue::~ImageQueue() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        for (auto& queue : queues_) queue.clear();
    }
    wake_.notify_all();
    for (std::thread& worker : workers_)
        if (worker.joinable()) worker.join();
}

bool ImageQueue::find(const std::string& key, size_t& queue, size_t& place) const {
    for (queue = 0; queue < 3; queue++)
        for (place = 0; place < queues_[queue].size(); place++)
            if (queues_[queue][place].key == key) return true;
    return false;
}

bool ImageQueue::push(const std::string& key, ImagePriority priority, Job job) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return false;
        size_t queue, place;
        if (find(key, queue, place)) {
            if (static_cast<size_t>(priority) > queue) {
                Item item = std::move(queues_[queue][place]);
                queues_[queue].erase(queues_[queue].begin() + static_cast<std::ptrdiff_t>(place));
                queues_[static_cast<size_t>(priority)].push_back(std::move(item));
            }
            return false;
        }
        queues_[static_cast<size_t>(priority)].push_back({key, std::move(job)});
    }
    // All: the one woken could be a worker only for Now.
    wake_.notify_all();
    return true;
}

bool ImageQueue::raise(const std::string& key, ImagePriority priority) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t queue, place;
        if (!find(key, queue, place)) return false;
        if (static_cast<size_t>(priority) <= queue) return true;
        Item item = std::move(queues_[queue][place]);
        queues_[queue].erase(queues_[queue].begin() + static_cast<std::ptrdiff_t>(place));
        queues_[static_cast<size_t>(priority)].push_back(std::move(item));
    }
    wake_.notify_all();
    return true;
}

bool ImageQueue::prioritize(const std::string& key, ImagePriority priority) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t queue, place;
        if (!find(key, queue, place)) return false;
        if (queue == static_cast<size_t>(priority)) return true;
        Item item = std::move(queues_[queue][place]);
        queues_[queue].erase(queues_[queue].begin() + static_cast<std::ptrdiff_t>(place));
        queues_[static_cast<size_t>(priority)].push_back(std::move(item));
    }
    wake_.notify_all();
    return true;
}

bool ImageQueue::drop(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t queue, place;
    if (!find(key, queue, place)) return false;
    queues_[queue].erase(queues_[queue].begin() + static_cast<std::ptrdiff_t>(place));
    return true;
}

void ImageQueue::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& queue : queues_) queue.clear();
}

void ImageQueue::holdAhead(bool held) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        aheadHeld_ = held;
    }
    if (!held) wake_.notify_all();
}

// reserved_ is complete before any job runs (a job runs only after a push,
// and push() needs the queue built) and never changes: read without the lock.
bool ImageQueue::onReserved() const {
    const std::thread::id me = std::this_thread::get_id();
    for (const std::thread::id& id : reserved_)
        if (id == me) return true;
    return false;
}

size_t ImageQueue::waiting() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queues_[0].size() + queues_[1].size() + queues_[2].size();
}

size_t ImageQueue::waiting(ImagePriority priority) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queues_[static_cast<size_t>(priority)].size();
}

bool ImageQueue::isWaiting(const std::string& key, ImagePriority priority) const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t queue, place;
    return find(key, queue, place) && queue == static_cast<size_t>(priority);
}

// The highest priority first, in the order asked; Ahead only when not held.
bool ImageQueue::next(Item& item, ImagePriority& priority, bool nowOnly) {
    for (size_t queue = 3; queue-- > 0;) {
        if (nowOnly && queue != static_cast<size_t>(ImagePriority::Now)) continue;
        if (queue == static_cast<size_t>(ImagePriority::Ahead) && aheadHeld_) continue;
        if (queues_[queue].empty()) continue;
        item = std::move(queues_[queue].front());
        queues_[queue].pop_front();
        priority = static_cast<ImagePriority>(queue);
        return true;
    }
    return false;
}

void ImageQueue::run(bool nowOnly) {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        Item item;
        ImagePriority priority = ImagePriority::Now;
        wake_.wait(lock, [&] { return stop_ || next(item, priority, nowOnly); });
        if (stop_) return;
        lock.unlock();
        // A job that throws is its own failure: the worker goes on with the next.
        try {
            if (item.job) item.job(priority);
        } catch (...) {
        }
        item = Item{};  // the job's captures go before the lock is taken again
        lock.lock();
    }
}

}  // namespace library
