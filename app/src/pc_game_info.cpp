//
//  pc_game_info.cpp
//  Equinox
//

#include "pc_game_info.hpp"

#include "BoxArtManager.hpp"
#include "HttpDownload.hpp"
#include "emu/CoverName.hpp"
#include "emu/PathUtf8.hpp"

#include <borealis.hpp>
#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace {

constexpr long kTimeoutSeconds = 8;
constexpr uint64_t kMaxShotBytes = 4 << 20;

struct SteamInfo {
    std::string facts, text;
};

// Read once each.
std::map<std::string, SteamInfo>& known() {
    static std::map<std::string, SteamInfo> infos;
    return infos;
}

// "The Witcher 3: Wild Hunt" and "the witcher 3 wild hunt" are the same game.
std::string keyOf(const std::string& name) {
    std::string key;
    for (unsigned char c : name)
        if (std::isalnum(c) || c >= 0x80)
            key += (char)std::tolower(c);
    return key;
}

std::string fileOf(const std::string& key, const char* extension) {
    return Settings::instance().working_dir() + "/steam/" + key + extension;
}

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(emu::fromUtf8(path), ec);
}

std::string steamLanguage() {
    static const std::map<std::string, std::string> names = {
        {"pt-BR", "brazilian"}, {"es", "spanish"},  {"es-419", "latam"},       {"fr", "french"},
        {"fr-CA", "french"},    {"de", "german"},   {"it", "italian"},         {"ja", "japanese"},
        {"ko", "koreana"},      {"ru", "russian"},  {"zh-Hans", "schinese"},   {"zh-Hant", "tchinese"},
        {"zh-CN", "schinese"},  {"zh-TW", "tchinese"}};
    const auto found = names.find(brls::Application::getLocale());
    return found == names.end() ? "english" : found->second;
}

std::string textOf(json_t* value) {
    const char* text = json_string_value(value);
    std::string out = text ? text : "";
    const std::pair<const char*, const char*> entities[] = {
        {"&quot;", "\""}, {"&#39;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}};
    for (const auto& [from, to] : entities)
        for (size_t at; (at = out.find(from)) != std::string::npos;)
            out.replace(at, std::string(from).size(), to);
    return out;
}

// Worker thread. False when the store could not be asked.
bool askSteam(const std::string& name, const std::string& key, const std::string& language) {
    std::string body, error;
    if (!httpGetToString("https://store.steampowered.com/api/storesearch/?cc=US&l=" + language +
                             "&term=" + emu::urlEncode(name),
                         body, kTimeoutSeconds, error))
        return false;
    json_int_t id = 0;
    json_t* found = json_loads(body.c_str(), 0, nullptr);
    if (!found)
        return false;
    size_t i;
    json_t* item;
    json_array_foreach(json_object_get(found, "items"), i, item) {
        if (id == 0 && keyOf(textOf(json_object_get(item, "name"))) == key)
            id = json_integer_value(json_object_get(item, "id"));
    }
    json_decref(found);

    // An empty file says the store does not have it.
    SteamInfo info;
    if (id != 0) {
        const std::string app = std::to_string(id);
        if (!httpGetToString("https://store.steampowered.com/api/appdetails?cc=US&l=" + language +
                                 "&appids=" + app,
                             body, kTimeoutSeconds, error))
            return false;
        json_t* root = json_loads(body.c_str(), 0, nullptr);
        if (!json_is_object(root)) {
            json_decref(root);
            return false;
        }
        json_t* data = json_object_get(json_object_get(root, app.c_str()), "data");
        auto add = [&info](const std::string& part) {
            if (!part.empty())
                info.facts += (info.facts.empty() ? "" : "  ·  ") + part;
        };
        add(textOf(json_object_get(json_object_get(data, "release_date"), "date")));
        add(textOf(json_object_get(json_array_get(json_object_get(data, "genres"), 0), "description")));
        add(textOf(json_array_get(json_object_get(data, "developers"), 0)));
        info.text = textOf(json_object_get(data, "short_description"));
        const std::string shot =
            textOf(json_object_get(json_array_get(json_object_get(data, "screenshots"), 0), "path_thumbnail"));
        json_decref(root);
        if (!shot.empty()) {
            const std::string target = fileOf(key, ".jpg"), part = target + ".part";
            std::error_code ec;
            auto fits = [](uint64_t done, uint64_t total) { return std::max(done, total) < kMaxShotBytes; };
            if (httpGetToFile(shot, part, kTimeoutSeconds, fits, error))
                std::filesystem::rename(emu::fromUtf8(part), emu::fromUtf8(target), ec);
            else
                std::filesystem::remove(emu::fromUtf8(part), ec);
        }
    }
    std::ofstream out(emu::fromUtf8(fileOf(key, ".txt")), std::ios::binary);
    out << info.facts << '\n' << info.text;
    return true;
}

} // namespace

PcGameInfo pcGameInfo(const Host& host, const AppInfo& app) {
    PcGameInfo info;
    if (BoxArtManager::instance().has_boxart(host, app.app_id))
        info.cover = BoxArtManager::get_texture_path(host, app.app_id);
    const std::string key = keyOf(app.name);
    auto found = known().find(key);
    if (found == known().end()) {
        std::ifstream in(emu::fromUtf8(fileOf(key, ".txt")), std::ios::binary);
        if (!in)
            return info;
        SteamInfo steam;
        std::getline(in, steam.facts);
        std::getline(in, steam.text, '\0');
        found = known().emplace(key, std::move(steam)).first;
    }
    info.facts = found->second.facts;
    info.text = found->second.text;
    if (exists(fileOf(key, ".jpg")))
        info.shot = fileOf(key, ".jpg");
    return info;
}

void fetchPcCover(const Host& host, const AppInfo& app, std::function<void()> changed) {
    static std::set<std::string> asked;
    if (BoxArtManager::instance().has_boxart(host, app.app_id) ||
        !asked.insert(BoxArtManager::get_texture_path(host, app.app_id)).second)
        return;
    GameStreamClient::instance().app_boxart(host, app.app_id, [host, app, changed](GSResult<Data> result) {
        if (!result.isSuccess())
            return;
        // Saving shrinks the image: not on the UI thread.
        const Data data = result.value();
        brls::async([host, app, changed, data] {
            BoxArtManager::instance().set_data(host, data, app.app_id);
            brls::sync(changed);
        });
    });
}

void fetchPcGameInfo(const Host& host, const AppInfo& app, bool online, std::function<void()> changed) {
    static std::set<std::string> asked;
    if (online)
        fetchPcCover(host, app, changed);

    const std::string key = keyOf(app.name);
    if (key.empty() || known().count(key) || !asked.insert(key).second)
        return;
    brls::async([name = app.name, key, language = steamLanguage(), changed] {
        std::error_code ec;
        std::filesystem::create_directories(emu::fromUtf8(fileOf("", "")), ec);
        if (askSteam(name, key, language))
            brls::sync(changed);
        else
            brls::sync([key] { asked.erase(key); });
    });
}
