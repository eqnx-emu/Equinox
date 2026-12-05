#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct json_t;

// A game installed on the console, marked as favorite.
struct SwitchFavorite {
    uint64_t id = 0;
    std::string title;
};

// Reads "switch_favorites": [{"id":"0100F2C0115B6000","title":"..."}]. The id is
// text: a JSON number may not hold 64 bits. Never fails: entries without a valid
// id, or already listed, are skipped.
std::vector<SwitchFavorite> parseSwitchFavorites(const json_t* array);
json_t* switchFavoritesJson(const std::vector<SwitchFavorite>& favorites);
