#include "PcGames.hpp"

#include "emu/CoverStore.hpp"
#include "emu/PathUtf8.hpp"

#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace {
std::string readAll(const std::string& path) {
    std::ifstream file(emu::fromUtf8(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
} // namespace

PcGames::PcGames(std::string path) : path(std::move(path)) {
    const std::string body = readAll(this->path);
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
    std::error_code ec;
    std::filesystem::remove(emu::fromUtf8(pictureFile(host)), ec);
    return games.erase(keyOf(host)) > 0;
}

bool PcGames::move(const Host& from, const Host& to) {
    std::lock_guard<std::mutex> lock(mutex);
    if (keyOf(from) != keyOf(to))
        emu::replaceFile(pictureFile(from), pictureFile(to));
    auto node = games.extract(keyOf(from));
    if (node.empty())
        return false;
    node.key() = keyOf(to);
    games.insert_or_assign(node.key(), std::move(node.mapped()));
    return keyOf(from) != keyOf(to);
}

std::string PcGames::pictureFile(const Host& host) const {
    std::string name = keyOf(host);
    for (char& c : name)
        if (!std::isalnum((unsigned char)c) && c != '.')
            c = '_';
    return emu::toUtf8(emu::fromUtf8(path).parent_path() / "pc-pictures" / name);
}

std::string PcGames::picture(const Host& host) const {
    const std::string file = pictureFile(host);
    std::error_code ec;
    return std::filesystem::exists(emu::fromUtf8(file), ec) ? file : "";
}

bool PcGames::setPicture(const Host& host, const std::string& image) {
    if (image.rfind("\xFF\xD8\xFF", 0) != 0 && image.rfind("\x89PNG", 0) != 0)
        return false;
    std::lock_guard<std::mutex> lock(mutex);
    const std::string file = pictureFile(host), part = file + ".part";
    if (readAll(file) == image)
        return false;
    std::error_code ec;
    std::filesystem::create_directories(emu::fromUtf8(file).parent_path(), ec);
    std::ofstream out(emu::fromUtf8(part), std::ios::binary | std::ios::trunc);
    out << image;
    out.close();
    if (!out.fail() && emu::replaceFile(part, file))
        return true;
    std::filesystem::remove(emu::fromUtf8(part), ec);
    return false;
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
