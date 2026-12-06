//
//  LibraryCatalog.cpp
//  Equinox
//

#include "LibraryCatalog.hpp"

#include "emu/DataRoot.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "torrent/core/magnet.h"
#include "torrent/core/sha1.h"
#include "torrent/core/util.h"

#include <jansson.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace library {

namespace {

// At most `limit` bytes, cut between characters; control characters become
// spaces, except the line breaks of a text that keeps them.
std::string clean(const char* text, size_t length, size_t limit, bool lines = false) {
    size_t cut = std::min(length, limit);
    // Not in the middle of a character: back to its first byte.
    while (cut < length && cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) cut--;
    std::string out(text, cut);
    for (char& c : out)
        if (static_cast<unsigned char>(c) < 0x20 && !(lines && c == '\n')) c = ' ';
    const size_t first = out.find_first_not_of(' '), last = out.find_last_not_of(' ');
    return first == std::string::npos ? std::string() : out.substr(first, last - first + 1);
}

std::string text(const json_t* object, const char* key, size_t limit, bool lines = false) {
    const json_t* value = json_object_get(object, key);
    return json_is_string(value) ? clean(json_string_value(value), json_string_length(value), limit, lines)
                                 : std::string();
}

std::vector<std::string> list(const json_t* object, const char* key, size_t most, size_t limit,
                              bool urls = false) {
    std::vector<std::string> out;
    const json_t* value = json_object_get(object, key);
    size_t index;
    json_t* item;
    json_array_foreach(value, index, item) {
        if (out.size() >= most) break;
        if (!json_is_string(item)) continue;
        const std::string one = clean(json_string_value(item), json_string_length(item), limit);
        if (!one.empty() && (!urls || validUrl(one))) out.push_back(one);
    }
    return out;
}

uint64_t titleIdOf(const std::string& hex) {
    if (hex.size() != 16 || hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return 0;
    return std::stoull(hex, nullptr, 16);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool readFile(const std::string& path, std::string& out, size_t limit, bool& tooLarge) {
    tooLarge = false;
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    if (!in) return false;
    out.resize(limit + 1);
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    out.resize(static_cast<size_t>(in.gcount()));
    tooLarge = out.size() > limit;
    return !tooLarge;
}

bool writeFile(const std::string& path, const std::string& data) {
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(path).parent_path(), ec);
    {
        std::ofstream out(emu::fromUtf8(path + ".tmp"), std::ios::binary | std::ios::trunc);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out.flush()) return false;
    }
    return emu::replaceKeepingBackup(emu::fromUtf8(path + ".tmp"), emu::fromUtf8(path),
                                     emu::fromUtf8(path + ".old"));
}

std::time_t modified(const std::string& path) {
    std::error_code ec;
    const auto time = fs::last_write_time(emu::fromUtf8(path), ec);
    if (ec) return 0;
    // To the system clock by the distance from now: file_time has no fixed epoch.
    const auto ago = fs::file_time_type::clock::now() - time;
    return std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now() -
        std::chrono::duration_cast<std::chrono::system_clock::duration>(ago));
}

}  // namespace

bool validUrl(const std::string& url) {
    if (url.size() > kMaxUrl) return false;
    const std::string start = lower(url.substr(0, 8));
    const size_t scheme = start.compare(0, 7, "http://") == 0 ? 7 : start.compare(0, 8, "https://") == 0 ? 8 : 0;
    if (scheme == 0 || url.size() == scheme) return false;
    return std::none_of(url.begin(), url.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u <= 0x20 || u == 0x7f || c == '"' || c == '<' || c == '>' || c == '\\';
    });
}

std::string fold(const std::string& text) {
    // U+00C0..U+00FF and U+0100..U+017F, each as its plain letter.
    static const char kLatin1[] = "aaaaaaaceeeeiiiidnooooo\0ouuuuy\0saaaaaaaceeeeiiiidnooooo\0ouuuuy\0y";
    static const char kLatinA[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooo"
                                  "rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    static_assert(sizeof(kLatin1) == 65 && sizeof(kLatinA) == 129, "one letter a code point");
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            out += static_cast<char>(std::tolower(c));
            i++;
            continue;
        }
        const size_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (length == 2 && i + 1 < text.size()) {
            uint32_t point = (c & 0x1Fu) << 6 | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            char plain = 0;
            if (point >= 0xC0 && point <= 0xFF) plain = kLatin1[point - 0xC0];
            else if (point >= 0x100 && point <= 0x17F) plain = kLatinA[point - 0x100];
            else if (point >= 0x410 && point <= 0x42F) point += 0x20;  // Cyrillic capitals
            else if (point >= 0x400 && point <= 0x40F) point += 0x50;
            if (plain) {
                out += plain;
            } else {
                out += static_cast<char>(0xC0 | point >> 6);
                out += static_cast<char>(0x80 | (point & 0x3F));
            }
            i += 2;
            continue;
        }
        out.append(text, i, length);
        i += length;
    }
    return out;
}

uint64_t sizeBytes(const std::string& text) {
    size_t i = text.find_first_not_of(' ');
    if (i == std::string::npos) return 0;
    // The last dot or comma followed by digits is the decimal one; the ones
    // before it only group thousands.
    size_t end = i;
    while (end < text.size() && (std::isdigit(static_cast<unsigned char>(text[end])) || text[end] == '.' || text[end] == ','))
        end++;
    const std::string number = text.substr(i, end - i);
    const size_t mark = number.find_last_of(".,");
    double value = 0, scale = 1;
    bool digits = false;
    for (size_t k = 0; k < number.size(); k++) {
        if (!std::isdigit(static_cast<unsigned char>(number[k]))) continue;
        digits = true;
        if (mark != std::string::npos && k > mark) value += (number[k] - '0') * (scale /= 10);
        else value = value * 10 + (number[k] - '0');
    }
    if (!digits) return 0;
    std::string unit = lower(text.substr(end));
    unit.erase(std::remove(unit.begin(), unit.end(), ' '), unit.end());
    double factor;
    if (unit == "b" || unit == "bytes") factor = 1;
    else if (unit == "k" || unit == "kb" || unit == "kib") factor = 1024.0;
    else if (unit == "m" || unit == "mb" || unit == "mib") factor = 1024.0 * 1024;
    else if (unit == "g" || unit == "gb" || unit == "gib") factor = 1024.0 * 1024 * 1024;
    else if (unit == "t" || unit == "tb" || unit == "tib") factor = 1024.0 * 1024 * 1024 * 1024;
    else return 0;
    const double bytes = value * factor;
    // Past this it is not the size of a game.
    if (bytes < 1 || bytes > 1024.0 * 1024 * 1024 * 1024 * 1024) return 0;
    return static_cast<uint64_t>(bytes + 0.5);
}

Problem parse(const std::string& text_, Catalog& out) {
    out = Catalog{};
    if (text_.size() > kMaxBytes) return Problem::TooLarge;
    json_error_t error;
    json_t* root = json_loadb(text_.data(), text_.size(), 0, &error);
    if (!root) return Problem::NotJson;
    if (!json_is_array(root)) {
        json_decref(root);
        return Problem::NotList;
    }
    auto link = std::make_unique<magnet_t>();
    std::set<std::string> seen;
    size_t index;
    json_t* item;
    json_array_foreach(root, index, item) {
        Entry entry;
        const json_t* magnet = json_object_get(item, "magnet");
        entry.title = text(item, "title", kMaxTitle);
        if (!json_is_object(item) || entry.title.empty() || !json_is_string(magnet) ||
            json_string_length(magnet) > MAGNET_MAX_URI ||
            strlen(json_string_value(magnet)) != json_string_length(magnet) ||
            !magnet_parse(json_string_value(magnet), link.get())) {
            out.ignored++;
            continue;
        }
        char id[41];
        hex20(id, link->info_hash);
        entry.id = id;
        if (out.entries.size() >= kMaxEntries || !seen.insert(entry.id).second) {
            out.ignored++;
            continue;
        }
        entry.magnet = json_string_value(magnet);
        entry.size = text(item, "size", 32);
        const json_t* year = json_object_get(item, "year");
        if (json_is_integer(year) && json_integer_value(year) >= 1900 && json_integer_value(year) <= 2999)
            entry.year = static_cast<int>(json_integer_value(year));
        entry.genre = list(item, "genre", kMaxListItems, 64);
        entry.interfaceLang = list(item, "interface_lang", kMaxListItems, 64);
        entry.voiceLang = list(item, "voice_lang", kMaxListItems, 64);
        entry.developer = text(item, "developer", kMaxField);
        entry.publisher = text(item, "publisher", kMaxField);
        entry.performance = text(item, "performance", kMaxField);
        entry.description = text(item, "description", kMaxDescription, true);
        entry.cover = text(item, "cover", kMaxUrl + 1);
        if (!validUrl(entry.cover)) entry.cover.clear();
        entry.screenshots = list(item, "screenshots", kMaxScreenshots, kMaxUrl + 1, true);
        entry.titleId = titleIdOf(text(item, "title_id", 32));
        out.entries.push_back(std::move(entry));
    }
    json_decref(root);
    std::stable_sort(out.entries.begin(), out.entries.end(),
                     [](const Entry& a, const Entry& b) { return fold(a.title) < fold(b.title); });
    return Problem::None;
}

std::string folder() { return std::string(emu::kDataRoot) + "/library"; }
std::string userFile() { return folder() + "/library.json"; }
std::string settingsFile() { return folder() + "/settings.json"; }

Store::Store(std::string folder) : folder_(std::move(folder)) {}

namespace {

const char* const kSorts[] = {"title", "title-desc", "year-new", "year-old", "size-big",
                              "size-small", "installed-last", "installed-first", "fits-first"};

json_t* readSettings(const std::string& path) {
    std::string body;
    bool tooLarge;
    json_t* root = readFile(path, body, 64 * 1024, tooLarge) ? json_loadb(body.data(), body.size(), 0, nullptr)
                                                             : nullptr;
    if (!json_is_object(root)) {
        json_decref(root);
        root = json_object();
    }
    return root;
}

bool writeSettings(const std::string& path, json_t* root) {
    char* dumped = json_dumps(root, JSON_INDENT(2));
    json_decref(root);
    const bool saved = dumped && writeFile(path, dumped);
    free(dumped);
    return saved;
}

}  // namespace

std::string Store::url() const {
    json_t* root = readSettings(folder_ + "/settings.json");
    const json_t* value = json_object_get(root, "url");
    std::string url = json_is_string(value) ? json_string_value(value) : "";
    json_decref(root);
    return validUrl(url) ? url : std::string();
}

bool Store::setUrl(const std::string& url) {
    if (!url.empty() && !validUrl(url)) return false;
    json_t* root = readSettings(folder_ + "/settings.json");
    json_object_set_new(root, "url", json_string(url.c_str()));
    return writeSettings(folder_ + "/settings.json", root);
}

Prefs Store::prefs() const {
    Prefs prefs;
    json_t* root = readSettings(folder_ + "/settings.json");
    const json_t* view = json_object_get(root, "view");
    prefs.grid = json_is_string(view) && strcmp(json_string_value(view), "grid") == 0;
    const json_t* sort = json_object_get(root, "sort");
    for (size_t i = 0; json_is_string(sort) && i < std::size(kSorts); i++)
        if (strcmp(json_string_value(sort), kSorts[i]) == 0) prefs.sort = static_cast<Sort>(i);
    prefs.fitsOnly = json_is_true(json_object_get(root, "fits_only"));
    json_decref(root);
    return prefs;
}

bool Store::setPrefs(const Prefs& prefs) {
    json_t* root = readSettings(folder_ + "/settings.json");
    json_object_set_new(root, "view", json_string(prefs.grid ? "grid" : "list"));
    json_object_set_new(root, "sort", json_string(kSorts[static_cast<size_t>(prefs.sort)]));
    json_object_set_new(root, "fits_only", json_boolean(prefs.fitsOnly));
    return writeSettings(folder_ + "/settings.json", root);
}

Loaded Store::load(bool refresh, const Fetch& fetch) const {
    Loaded loaded;
    const std::string address = url();
    bool tooLarge = false;
    std::string body;
    if (!address.empty()) {
        loaded.source = Source::Url;
        if (refresh) {
            Catalog fresh;
            if (!fetch || !fetch(address, body))
                loaded.problem = body.size() > kMaxBytes ? Problem::TooLarge : Problem::Network;
            else
                loaded.problem = parse(body, fresh);
            // Only a good one replaces the copy kept.
            if (loaded.problem == Problem::None && writeFile(cacheFile(), body) &&
                writeFile(cacheUrlFile(), address)) {
                loaded.catalog = std::move(fresh);
                loaded.readAt = std::time(nullptr);
                return loaded;
            }
            if (loaded.problem == Problem::None) {  // read, but not kept: shown all the same
                loaded.catalog = std::move(fresh);
                loaded.readAt = std::time(nullptr);
                return loaded;
            }
        }
        // The copy of another address is not this library.
        std::string kept;
        if (readFile(cacheUrlFile(), kept, kMaxUrl, tooLarge) && kept == address &&
            readFile(cacheFile(), body, kMaxBytes, tooLarge) && parse(body, loaded.catalog) == Problem::None) {
            loaded.readAt = modified(cacheFile());
            loaded.stale = loaded.problem != Problem::None;
        } else {
            loaded.catalog = Catalog{};
        }
        return loaded;
    }
    std::error_code ec;
    if (!fs::exists(emu::fromUtf8(userFile()), ec)) return loaded;
    loaded.source = Source::Card;
    if (!readFile(userFile(), body, kMaxBytes, tooLarge))
        loaded.problem = tooLarge ? Problem::TooLarge : Problem::Unreadable;
    else
        loaded.problem = parse(body, loaded.catalog);
    if (loaded.problem == Problem::None) loaded.readAt = std::time(nullptr);
    return loaded;
}

std::string Store::imagePath(const std::string& url) const {
    uint8_t digest[20];
    sha1(url.data(), url.size(), digest);
    char name[41];
    hex20(name, digest);
    return folder_ + "/cache/images/" + name;
}

void Store::pruneImages(const Catalog& catalog) const {
    std::set<std::string> kept;
    for (const Entry& entry : catalog.entries) {
        if (!entry.cover.empty()) kept.insert(emu::toUtf8(emu::fromUtf8(imagePath(entry.cover)).filename()));
        for (const std::string& shot : entry.screenshots)
            kept.insert(emu::toUtf8(emu::fromUtf8(imagePath(shot)).filename()));
    }
    std::error_code ec;
    std::vector<fs::path> gone;
    for (fs::directory_iterator it(emu::fromUtf8(folder_ + "/cache/images"), ec), end; !ec && it != end;
         it.increment(ec))
        if (!kept.count(emu::toUtf8(it->path().filename()))) gone.push_back(it->path());
    for (const fs::path& path : gone) fs::remove(path, ec);
}

}  // namespace library
