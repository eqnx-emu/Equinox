//
//  DecodedCache.cpp
//  Equinox
//

#include "DecodedCache.hpp"

#include "emu/PathUtf8.hpp"

#include <filesystem>
#include <system_error>

DecodedCache& DecodedCache::shared() {
    static DecodedCache cache;
    return cache;
}

CachedPixels DecodedCache::get(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = byKey_.find(key);
    if (found == byKey_.end()) return {};
    order_.splice(order_.begin(), order_, found->second);
    return found->second->image;
}

void DecodedCache::put(const std::string& key, const CachedPixels& image) noexcept {
    const size_t size = image.bytes();
    std::lock_guard<std::mutex> lock(mutex_);
    if (const auto found = byKey_.find(key); found != byKey_.end()) {
        bytes_ -= found->second->image.bytes();
        order_.erase(found->second);
        byKey_.erase(found);
    }
    if (!image.pixels || size == 0 || size > budget_) return;
    while (bytes_ + size > budget_ && !order_.empty()) {
        bytes_ -= order_.back().image.bytes();
        byKey_.erase(order_.back().key);
        order_.pop_back();
    }
    // Out of memory for the bookkeeping: simply not kept. Never thrown, as
    // it runs in brls::sync.
    try {
        order_.push_front({key, image});
        try {
            byKey_[key] = order_.begin();
        } catch (...) {
            order_.pop_front();
            return;
        }
        bytes_ += size;
    } catch (...) {
    }
}

void DecodedCache::erase(const std::string& key) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = byKey_.find(key);
    if (found == byKey_.end()) return;
    bytes_ -= found->second->image.bytes();
    order_.erase(found->second);
    byKey_.erase(found);
}

void DecodedCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    order_.clear();
    byKey_.clear();
    bytes_ = 0;
}

size_t DecodedCache::bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bytes_;
}

size_t DecodedCache::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return order_.size();
}

std::string decodedKey(const std::string& path, int minWidth) { return path + "|" + std::to_string(minWidth); }

std::string fileStamp(const std::string& path) {
    std::error_code ec;
    const auto file = emu::fromUtf8(path);
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) return "";
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) return "";
    return std::to_string(size) + "|" + std::to_string(static_cast<long long>(time.time_since_epoch().count()));
}
