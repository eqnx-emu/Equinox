//
//  LibraryImages.hpp
//  Equinox
//
//  The order in which the library's pictures are downloaded. The game that is
//  open or focused goes first, then the covers of the page on the screen, then
//  the covers of the page after it, which wait while a game's sheet is open.
//  One job per picture, by its address; a job asked for again with a higher
//  priority moves ahead, one no longer wanted is taken out before it runs.
//

#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace library {

enum class ImagePriority {
    Ahead = 0,  // the covers of the page after the one on the screen
    Page = 1,   // the covers of the page on the screen
    Now = 2,    // the game open or focused: its cover and screenshots
};

// "now", "page", "ahead": for the log.
const char* nameOf(ImagePriority priority);

class ImageQueue {
  public:
    // Told the priority it was taken at: the last one asked, not the first.
    using Job = std::function<void(ImagePriority)>;

    // `forNow` of the workers take only Now jobs: the game focused never
    // waits behind covers that are slow to come.
    explicit ImageQueue(size_t workers, size_t forNow = 1);
    // The jobs still waiting are dropped; the ones running are waited for.
    ~ImageQueue();
    ImageQueue(const ImageQueue&) = delete;
    ImageQueue& operator=(const ImageQueue&) = delete;

    // Queued once per key. Asked again while it waits: it keeps its job and
    // moves up when the priority is higher, never down. False when the key
    // was waiting already.
    bool push(const std::string& key, ImagePriority priority, Job job);
    // A waiting job up to this priority, never down. False when it is not
    // waiting.
    bool raise(const std::string& key, ImagePriority priority);
    // A waiting job to exactly this priority, up or down. False when it is
    // not waiting (never queued, running or done).
    bool prioritize(const std::string& key, ImagePriority priority);
    // Out of the queue before it runs. False when it was not waiting.
    bool drop(const std::string& key);
    // Every waiting job, out.
    void clear();
    // The Ahead jobs wait while held; the others go on. Not nested.
    void holdAhead(bool held);

    // Inside a job: whether the worker running it is one of the `forNow`, for
    // the log. False on any other thread.
    bool onReserved() const;

    // For the tests.
    size_t waiting() const;
    size_t waiting(ImagePriority priority) const;
    bool isWaiting(const std::string& key, ImagePriority priority) const;

  private:
    struct Item {
        std::string key;
        Job job;
    };

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queues_[3];  // by ImagePriority
    bool stop_ = false, aheadHeld_ = false;
    std::vector<std::thread> workers_;
    // Of the workers kept for Now: set in the constructor, before any job, and never
    // changed after (join() changes a std::thread, not this).
    std::vector<std::thread::id> reserved_;

    void run(bool nowOnly);
    // The queue and place of a waiting key, under the lock. False when absent.
    bool find(const std::string& key, size_t& queue, size_t& place) const;
    bool next(Item& item, ImagePriority& priority, bool nowOnly);  // under the lock
};

}  // namespace library
