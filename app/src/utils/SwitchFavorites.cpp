#include "SwitchFavorites.hpp"

#include <jansson.h>

#include <algorithm>
#include <charconv>
#include <cstdio>

std::vector<SwitchFavorite> parseSwitchFavorites(const json_t* array) {
    std::vector<SwitchFavorite> out;
    size_t i;
    json_t* item;
    json_array_foreach(array, i, item) {
        const char* id = json_string_value(json_object_get(item, "id"));
        const char* title = json_string_value(json_object_get(item, "title"));
        const std::string text = id ? id : "";
        SwitchFavorite favorite;
        const auto read = std::from_chars(text.data(), text.data() + text.size(), favorite.id, 16);
        if (text.empty() || read.ec != std::errc() || read.ptr != text.data() + text.size() ||
            std::any_of(out.begin(), out.end(), [&](const SwitchFavorite& f) { return f.id == favorite.id; }))
            continue;
        favorite.title = title && *title ? title : text;
        out.push_back(std::move(favorite));
    }
    return out;
}

json_t* switchFavoritesJson(const std::vector<SwitchFavorite>& favorites) {
    json_t* array = json_array();
    for (const SwitchFavorite& favorite : favorites) {
        char id[17];
        std::snprintf(id, sizeof id, "%016llX", static_cast<unsigned long long>(favorite.id));
        json_t* item = json_object();
        json_object_set_new(item, "id", json_string(id));
        json_object_set_new(item, "title", json_string(favorite.title.c_str()));
        json_array_append_new(array, item);
    }
    return array;
}
