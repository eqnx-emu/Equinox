#include "PcGames.hpp"

#include "emu/CoverStore.hpp"
#include "emu/PathUtf8.hpp"

#include <jansson.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

PcGames::PcGames(std::string path) : path(std::move(path)) {
    std::ifstream file(emu::fromUtf8(this->path), std::ios::binary);
    const std::string body((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    json_t* root = json_loadb(body.data(), body.size(), 0, nullptr);
    const char* key;
    json_t* list;
    json_object_foreach(root, key, list) {
        size_t i;
        json_t* game;
        json_array_foreach(list, i, game) {
            const char* name = json_string_value(json_object_get(game, "name"));
            const json_t* id = json_object_get(game, "id");
            if (name && json_is_integer(id))
                games[key].push_back({name, (int)json_integer_value(id)});
        }
    }
    json_decref(root);
}

std::string PcGames::keyOf(const Host& host) {
    // PCs that cannot read their network card all report 00:00:00:00:00:00.
    return host.mac.find_first_not_of("0:-") != std::string::npos ? host.mac : "address:" + host.preferred_address();
}

std::vector<App> PcGames::get(const Host& host) const {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = games.find(keyOf(host));
    return found == games.end() ? std::vector<App>{} : found->second;
}

bool PcGames::set(const Host& host, const std::vector<App>& next) {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<App>& known = games[keyOf(host)];
    if (std::equal(known.begin(), known.end(), next.begin(), next.end(),
                   [](const App& l, const App& r) { return l.app_id == r.app_id && l.name == r.name; }))
        return false;
    known = next;
    return true;
}

bool PcGames::forget(const Host& host) {
    std::lock_guard<std::mutex> lock(mutex);
    return games.erase(keyOf(host)) > 0;
}

bool PcGames::move(const Host& from, const Host& to) {
    std::lock_guard<std::mutex> lock(mutex);
    auto node = games.extract(keyOf(from));
    if (node.empty())
        return false;
    node.key() = keyOf(to);
    games.insert_or_assign(node.key(), std::move(node.mapped()));
    return keyOf(from) != keyOf(to);
}

bool PcGames::save() {
    // Held until the file is in place, so the newest list is the one that stays.
    std::lock_guard<std::mutex> one(writing);
    json_t* root = json_object();
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& [key, list] : games) {
            json_t* out = json_array();
            for (const App& game : list)
                json_array_append_new(out, json_pack("{s:s, s:i}", "name", game.name.c_str(), "id", game.app_id));
            json_object_set_new(root, key.c_str(), out);
        }
    }
    char* dumped = json_dumps(root, JSON_COMPACT);
    json_decref(root);
    if (!dumped)
        return false;
    const std::string part = path + ".part";
    std::ofstream file(emu::fromUtf8(part), std::ios::binary | std::ios::trunc);
    file << dumped;
    std::free(dumped);
    file.close();
    if (!file.fail() && emu::replaceFile(part, path))
        return true;
    std::error_code ec;
    std::filesystem::remove(emu::fromUtf8(part), ec);
    return false;
}
