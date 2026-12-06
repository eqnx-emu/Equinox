#include "SwitchFavorites.hpp"

#include <jansson.h>

#include <algorithm>
#include <charconv>
#include <cstdio>

std::string switchGameKey(uint64_t id) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llX", static_cast<unsigned long long>(id));
    return text;
}

std::optional<uint64_t> parseSwitchGameKey(const std::string& text) {
    uint64_t id = 0;
    const auto read = std::from_chars(text.data(), text.data() + text.size(), id, 16);
    if (text.empty() || read.ec != std::errc() || read.ptr != text.data() + text.size())
        return std::nullopt;
    return id;
}

std::vector<SwitchFavorite> parseSwitchFavorites(const json_t* array) {
    std::vector<SwitchFavorite> out;
    size_t i;
    json_t* item;
    json_array_foreach(array, i, item) {
        const char* id = json_string_value(json_object_get(item, "id"));
        const char* title = json_string_value(json_object_get(item, "title"));
        const std::string text = id ? id : "";
        const auto read = parseSwitchGameKey(text);
        if (!read || std::any_of(out.begin(), out.end(), [&](const SwitchFavorite& f) { return f.id == *read; }))
            continue;
        SwitchFavorite favorite;
        favorite.id = *read;
        favorite.title = title && *title ? title : text;
        out.push_back(std::move(favorite));
    }
    return out;
}

json_t* switchFavoritesJson(const std::vector<SwitchFavorite>& favorites) {
    json_t* array = json_array();
    for (const SwitchFavorite& favorite : favorites) {
        json_t* item = json_object();
        json_object_set_new(item, "id", json_string(switchGameKey(favorite.id).c_str()));
        json_object_set_new(item, "title", json_string(favorite.title.c_str()));
        json_array_append_new(array, item);
    }
    return array;
}
