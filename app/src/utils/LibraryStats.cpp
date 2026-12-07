//
//  LibraryStats.cpp
//  Equinox
//

#include "LibraryStats.hpp"

#include "emu/PathUtf8.hpp"

#include <jansson.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <system_error>

namespace fs = std::filesystem;

namespace library {

namespace {

// 0 to 2147483647, written as a whole number (or one with ".0", or digits in
// a string); -1 otherwise, past UINT32 included.
int32_t countIn(const json_t* object, const char* key) {
    const json_t* value = json_object_get(object, key);
    long long n = -1;
    if (json_is_integer(value)) {
        n = json_integer_value(value);
    } else if (json_is_real(value)) {
        const double d = json_real_value(value);
        if (d >= 0 && d <= 2147483647.0 && d == static_cast<double>(static_cast<long long>(d)))
            n = static_cast<long long>(d);
    } else if (json_is_string(value)) {
        const std::string text(json_string_value(value), json_string_length(value));
        if (!text.empty() && text.size() <= 10 && text.find_first_not_of("0123456789") == std::string::npos)
            n = std::stoll(text);
    }
    return n >= 0 && n <= std::numeric_limits<int32_t>::max() ? static_cast<int32_t>(n) : -1;
}

bool readText(const std::string& path, std::string& out, size_t limit, bool& tooLarge) {
    tooLarge = false;
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    if (!in) return false;
    out.resize(limit + 1);
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    if (in.bad()) return false;
    out.resize(static_cast<size_t>(in.gcount()));
    tooLarge = out.size() > limit;
    return !tooLarge;
}

bool writeText(const std::string& path, const std::string& text) {
    std::ofstream out(emu::fromUtf8(path), std::ios::binary | std::ios::trunc);
    return out && out.write(text.data(), static_cast<std::streamsize>(text.size())) && out.flush();
}

std::time_t modifiedAt(const std::string& path) {
    std::error_code ec;
    const auto time = fs::last_write_time(emu::fromUtf8(path), ec);
    if (ec) return 0;
    const auto ago = fs::file_time_type::clock::now() - time;
    return std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(ago));
}

}  // namespace

uint64_t topicOf(const std::string& digits) {
    if (digits.empty() || digits.size() > 19 || digits.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(digits);
}

Problem parseStats(const std::string& text, StatsByTopic& out) {
    out.clear();
    json_t* root = json_loadb(text.data(), text.size(), 0, nullptr);
    if (!root) return Problem::NotJson;
    if (!json_is_object(root)) {
        json_decref(root);
        return Problem::NotList;
    }
    out.reserve(json_object_size(root));
    const char* key;
    json_t* value;
    json_object_foreach(root, key, value) {
        const uint64_t topic = topicOf(key);
        if (topic == 0 || !json_is_object(value)) continue;
        Swarm swarm;
        swarm.seeds = countIn(value, "seeds");
        if (swarm.seeds < 0) continue;
        swarm.leeches = countIn(value, "leeches");
        out[topic] = swarm;
    }
    json_decref(root);
    return Problem::None;
}

Problem parseStatsFile(const std::string& path, StatsByTopic& out) {
    out.clear();
    std::string text;
    bool tooLarge = false;
    if (!readText(path, text, kMaxStatsBytes, tooLarge)) return tooLarge ? Problem::TooLarge : Problem::Unreadable;
    return parseStats(text, out);
}

size_t applyStats(const StatsByTopic& stats, std::vector<Entry>& entries) {
    size_t given = 0;
    if (stats.empty()) return given;
    for (Entry& entry : entries) {
        if (entry.topic == 0) continue;
        const auto found = stats.find(entry.topic);
        if (found == stats.end()) continue;
        entry.seeders = found->second.seeds;
        entry.leechers = found->second.leeches;
        given++;
    }
    return given;
}

LoadedStats loadStats(const Store& store, bool refresh, const Fetch& fetch, std::time_t now) {
    LoadedStats loaded;
    std::error_code ec;
    const std::string address = store.statsUrl();
    if (address.empty()) {
        if (!fs::exists(emu::fromUtf8(store.userStatsFile()), ec)) return loaded;
        loaded.source = Source::Card;
        loaded.problem = parseStatsFile(store.userStatsFile(), loaded.stats);
        if (loaded.problem == Problem::None) loaded.readAt = now;
        return loaded;
    }
    loaded.source = Source::Url;
    const std::string cacheFile = store.statsCacheFile();
    std::string keptOf;
    bool tooLarge = false;
    const bool mine = readText(store.statsCacheUrlFile(), keptOf, kMaxUrl, tooLarge) && keptOf == address;
    const std::time_t keptAt = mine ? modifiedAt(cacheFile) : 0;
    const auto kept = [&] { return mine && parseStatsFile(cacheFile, loaded.stats) == Problem::None; };
    if (!refresh && keptAt > 0 && now - keptAt < kStatsEvery && kept()) {
        loaded.readAt = keptAt;
        return loaded;
    }
    // Downloaded beside the copy, read from there; the copy stays until the new one is good.
    static std::atomic<unsigned> downloads{0};
    const std::string part = cacheFile + "." + std::to_string(++downloads) + ".part";
    fs::create_directories(emu::fromUtf8(cacheFile).parent_path(), ec);
    StatsByTopic fresh;
    loaded.problem = fetch ? fetch(address, part) : Problem::Network;
    if (loaded.problem == Problem::None) loaded.problem = parseStatsFile(part, fresh);
    // The address was changed meanwhile: these are not its statistics.
    if (loaded.problem == Problem::None && store.statsUrl() != address) loaded.problem = Problem::Network;
    if (loaded.problem == Problem::None) {
        const fs::path cache = emu::fromUtf8(cacheFile), old = emu::fromUtf8(cacheFile + ".old");
        fs::remove(old, ec);
        fs::rename(cache, old, ec);
        ec.clear();
        fs::rename(emu::fromUtf8(part), cache, ec);
        if (ec) {
            if (!fs::exists(cache, ec)) fs::rename(old, cache, ec);
            fs::remove(emu::fromUtf8(part), ec);
        } else {
            fs::remove(old, ec);
            writeText(store.statsCacheUrlFile(), address);
        }
        loaded.stats = std::move(fresh);
        loaded.readAt = now;
        return loaded;
    }
    fs::remove(emu::fromUtf8(part), ec);
    loaded.stats.clear();
    if (kept()) {
        loaded.readAt = keptAt;
        loaded.stale = true;
    } else {
        loaded.stats.clear();
    }
    return loaded;
}

}  // namespace library
