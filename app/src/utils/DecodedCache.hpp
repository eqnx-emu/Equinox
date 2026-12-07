//
//  DecodedCache.hpp
//  Equinox
//
//  Pictures of the details already decoded, kept in memory a while: a game
//  seen a moment ago shows its cover and screenshots in the same frame, with
//  no file read and no decode. Least recently used first out, under a budget
//  in bytes of pixels.
//

#pragma once

#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

// RGBA pixels as the decoder gave them.
struct CachedPixels {
    std::shared_ptr<unsigned char> pixels;
    int width = 0, height = 0;
    size_t bytes() const {
        return width > 0 && height > 0 ? static_cast<size_t>(width) * static_cast<size_t>(height) * 4 : 0;
    }
};

// What the details keep: about 25 screenshots and covers at the size drawn,
// docked. Freed whole by clear().
constexpr size_t kDecodedCacheBytes = 20 * 1024 * 1024;

class DecodedCache {
  public:
    explicit DecodedCache(size_t budget = kDecodedCacheBytes) : budget_(budget) {}
    DecodedCache(const DecodedCache&) = delete;
    DecodedCache& operator=(const DecodedCache&) = delete;

    // The app's, for the details panel.
    static DecodedCache& shared();

    // The pixels of `key`, now the most recently used; empty when absent.
    CachedPixels get(const std::string& key);
    // Kept as the most recently used; the least recently used go until it
    // fits. One larger than the whole budget, or with no pixels, is not kept.
    // Never throws: it runs in brls::sync.
    void put(const std::string& key, const CachedPixels& image) noexcept;
    void erase(const std::string& key);
    // Everything, at once: before memory is needed elsewhere.
    void clear();

    size_t bytes() const;
    size_t count() const;
    size_t budget() const { return budget_; }

  private:
    struct Item {
        std::string key;
        CachedPixels image;
    };

    const size_t budget_;
    mutable std::mutex mutex_;
    std::list<Item> order_;  // most recently used first
    std::unordered_map<std::string, std::list<Item>::iterator> byKey_;
    size_t bytes_ = 0;
};

// The key of a file decoded at a width: with its size and time on the card,
// so a file written again is decoded again. Empty when the file cannot be
// read (then nothing is kept for it).
std::string decodedKey(const std::string& path, int minWidth);
