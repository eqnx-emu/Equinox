//
//  LibraryStats.hpp
//  Equinox
//
//  How many sources each game of the catalog has, from a file of statistics
//  the user points to, read with the catalog: one object whose keys are the
//  games' topic_id and whose values say {"seeds": n, "leeches": n}. A game in
//  it shows these at once and its trackers are not asked; a game not in it
//  goes on as before (the trackers, then the peers of an announce).
//
//  Its address is the user's (the library's options), or, without one, the
//  file library_stats.json beside library.json on the card. None is built in.
//

#pragma once

#include "LibraryCatalog.hpp"

#include <cstdint>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

namespace library {

constexpr size_t kMaxStatsBytes = 16 * 1024 * 1024;  // of the file: ~60 bytes a game, room for 200,000
// Downloaded again when the catalog is updated, or when the copy kept is this old.
constexpr std::time_t kStatsEvery = 24 * 60 * 60;
// A copy kept is used when a download fails, but not when it is this old.
constexpr std::time_t kStatsStale = 7 * 24 * 60 * 60;

struct Swarm {
    int32_t seeds = -1;    // 0 to 2147483647
    int32_t leeches = -1;  // -1 when not said
};
using StatsByTopic = std::unordered_map<uint64_t, Swarm>;

// "123456": a topic id of 1 to 19 digits; 0 when it is not one.
uint64_t topicOf(const std::string& digits);

// The file's text, read in order with no JSON tree in memory: None,
// NotJson, or NotList (JSON, but not an object). An
// entry whose key is not a topic id, or whose seeds are missing, negative,
// not whole or past 2147483647, is left out; leeches like that are -1.
Problem parseStats(const std::string& text, StatsByTopic& out);
// The same from a file, at most kMaxStatsBytes (else TooLarge); Unreadable
// when it cannot be read.
Problem parseStatsFile(const std::string& path, StatsByTopic& out);

// The games with a topic in `stats` take its seeds and leeches as their
// sources, over anything the catalog said. How many did.
size_t applyStats(const StatsByTopic& stats, std::vector<Entry>& entries);

struct LoadedStats {
    StatsByTopic stats;
    Source source = Source::None;      // Url, Card (library_stats.json), or None
    Problem problem = Problem::None;   // of this read; the stats may be an older copy
    std::time_t readAt = 0;            // when the stats used were read; 0 without
    bool stale = false;                // an older copy is used: the download failed
};

// As Store::load does for the catalog. With an address: the copy kept, when
// it is of this address and younger than kStatsEvery and `refresh` is false;
// else downloaded beside it, and kept only when it reads well (a failure
// keeps the old copy, marked stale). Without one: library_stats.json on the
// card, if there is one.
LoadedStats loadStats(const Store& store, bool refresh, const Fetch& fetch, std::time_t now = std::time(nullptr));

}  // namespace library
