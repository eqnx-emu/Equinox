//
//  LibraryCatalog.cpp
//  Equinox
//

#include "LibraryCatalog.hpp"
#include "LibraryStats.hpp"

#include "emu/DataRoot.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "../torrent/core/magnet.h"
#include "../torrent/core/sha1.h"
#include "../torrent/core/util.h"

#include <jansson.h>

#include <algorithm>
#include <initializer_list>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string_view>
#include <system_error>
#include <unordered_set>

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

// A count the catalog may write as a number or as a string of digits: -1
// when absent, negative, not whole or not a number.
int32_t countOf(const json_t* object, std::initializer_list<const char*> keys) {
    for (const char* key : keys) {
        const json_t* value = json_object_get(object, key);
        long long n = -1;
        if (json_is_integer(value)) {
            n = json_integer_value(value);
        } else if (json_is_real(value)) {
            const double d = json_real_value(value);
            if (d >= 0 && d < 2147483647.0 && d == static_cast<double>(static_cast<long long>(d)))
                n = static_cast<long long>(d);
        } else if (json_is_string(value)) {
            const char* text = json_string_value(value);
            const size_t length = json_string_length(value);
            if (length > 0 && length <= 10 && std::all_of(text, text + length, [](char c) { return c >= '0' && c <= '9'; }))
                n = std::stoll(std::string(text, length));
        }
        if (value) return n >= 0 && n <= 2147483647LL ? static_cast<int32_t>(n) : -1;
    }
    return -1;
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

// A version as the catalog writes it: a whole number that fits 32 bits. 0 when
// absent or not one.
uint32_t versionOf(const json_t* object, const char* key) {
    const json_t* value = json_object_get(object, key);
    if (!json_is_integer(value)) return 0;
    const json_int_t n = json_integer_value(value);
    return n > 0 && n <= UINT32_MAX ? static_cast<uint32_t>(n) : 0;
}

// "updates": the ones with a version, newest first, at most kMaxUpdates.
std::vector<Update> updatesOf(const json_t* object) {
    std::vector<Update> out;
    const json_t* value = json_object_get(object, "updates");
    size_t index;
    json_t* item;
    json_array_foreach(value, index, item) {
        if (out.size() >= kMaxUpdates) break;
        if (!json_is_object(item)) continue;
        const uint32_t version = versionOf(item, "version");
        if (version == 0) continue;
        std::string date = text(item, "date", 10);
        if (date.size() != 10) date.clear();
        out.push_back({version, date});
    }
    return out;
}

// "dlcs": the ones with a title id, at most kMaxDlcs.
std::vector<Dlc> dlcsOf(const json_t* object) {
    std::vector<Dlc> out;
    const json_t* value = json_object_get(object, "dlcs");
    size_t index;
    json_t* item;
    json_array_foreach(value, index, item) {
        if (out.size() >= kMaxDlcs) break;
        if (!json_is_object(item)) continue;
        const uint64_t titleId = titleIdOf(text(item, "title_id", 32));
        if (titleId == 0) continue;
        out.push_back({titleId, text(item, "name", kMaxTitle), versionOf(item, "version")});
    }
    return out;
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
    // "GB" by 1000, as the sizes and the free space the app shows: what is short adds up on the
    // screen. "GiB" by 1024.
    double factor;
    if (unit == "b" || unit == "bytes") factor = 1;
    else if (unit == "k" || unit == "kb") factor = 1e3;
    else if (unit == "m" || unit == "mb") factor = 1e6;
    else if (unit == "g" || unit == "gb") factor = 1e9;
    else if (unit == "t" || unit == "tb") factor = 1e12;
    else if (unit == "kib") factor = 1024.0;
    else if (unit == "mib") factor = 1024.0 * 1024;
    else if (unit == "gib") factor = 1024.0 * 1024 * 1024;
    else if (unit == "tib") factor = 1024.0 * 1024 * 1024 * 1024;
    else return 0;
    const double bytes = value * factor;
    // Past this it is not the size of a game.
    if (bytes < 1 || bytes > 1024.0 * 1024 * 1024 * 1024 * 1024) return 0;
    return static_cast<uint64_t>(bytes + 0.5);
}

std::string searchKey(const std::string& title, const std::string& developer, const std::string& publisher,
                      const std::vector<std::string>& genre, const std::string& written) {
    std::string key = fold(title);
    for (const std::string* part : {&developer, &publisher}) key += "\n" + fold(*part);
    for (const std::string& one : genre) key += "\n" + fold(one);
    if (!written.empty() && written != title) key += "\n" + fold(written);
    return key;
}

std::string cleanTitle(const std::string& title) {
    // Each "[" remembers where the text stood; its "]" goes back there.
    std::string kept;
    std::vector<size_t> open;
    for (const char c : title) {
        if (c == '[') {
            open.push_back(kept.size());
            kept += c;
        } else if (c == ']' && !open.empty()) {
            kept.resize(open.back());
            open.pop_back();
            kept += ' ';
        } else {
            kept += c;
        }
    }
    std::string out;
    for (const char c : kept) {
        const bool space = c == ' ' || c == '\t';
        if (!space) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? title : out;
}

// "No magnet" entries are told apart by where they sit: their id is empty.
std::string entryKey(const Entry& entry) {
    if (!entry.id.empty()) return entry.id;
    // A file-only game has no line in the catalog: its TitleID is its key.
    return entry.fileOnly ? "@" + std::to_string(entry.titleId) : "#" + std::to_string(entry.offset);
}

namespace {
// Standard base64 with its padding; empty for anything else.
std::vector<uint8_t> fromBase64(const char* text, size_t length) {
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    if (length == 0 || length % 4 != 0) return {};
    std::vector<uint8_t> out;
    out.reserve(length / 4 * 3);
    for (size_t i = 0; i < length; i += 4) {
        const bool last = i + 4 == length;
        const int pad = last ? (text[i + 3] == '=') + (text[i + 2] == '=') : 0;
        if (pad == 1 && text[i + 2] == '=') return {};
        uint32_t group = 0;
        for (size_t j = 0; j < 4; j++) {
            const int v = j >= 4 - static_cast<size_t>(pad) ? 0 : value(text[i + j]);
            if (v < 0) return {};
            group = group << 6 | static_cast<uint32_t>(v);
        }
        out.push_back(static_cast<uint8_t>(group >> 16));
        if (pad < 2) out.push_back(static_cast<uint8_t>(group >> 8));
        if (pad < 1) out.push_back(static_cast<uint8_t>(group));
    }
    return out;
}

// The entry's info_dict when it is the magnet's.
void readInfoDict(const json_t* item, const magnet_t* link, Details& details) {
    const json_t* value = json_object_get(item, "info_dict");
    if (!value) return;
    details.infoDictRefused = true;
    if (!json_is_string(value) || json_string_length(value) > (kMaxInfoDict + 2) / 3 * 4) return;
    std::vector<uint8_t> info = fromBase64(json_string_value(value), json_string_length(value));
    if (info.empty() || info.size() > kMaxInfoDict) return;
    uint8_t hash[20];
    sha1(info.data(), info.size(), hash);
    if (memcmp(hash, link->info_hash, sizeof hash) != 0) return;
    details.infoDict = std::move(info);
    details.infoDictRefused = false;
}

// What one element of the list says. False when it is not an entry: no title,
// or a magnet that is there and not usable.
bool readEntry(const json_t* item, magnet_t* link, Entry& entry, Details* details) {
    if (!json_is_object(item)) return false;
    const json_t* magnet = json_object_get(item, "magnet");
    // Absent or null: the entry has no download, and is kept for what it says.
    const bool hasMagnet = magnet && !json_is_null(magnet);
    const std::string written = text(item, "title", kMaxTitle);
    entry.title = cleanTitle(written);
    if (entry.title.empty()) return false;
    if (hasMagnet) {
        if (!json_is_string(magnet) || json_string_length(magnet) > MAGNET_MAX_URI ||
            strlen(json_string_value(magnet)) != json_string_length(magnet) ||
            !magnet_parse(json_string_value(magnet), link))
            return false;
        char id[41];
        hex20(id, link->info_hash);
        entry.id = id;
    }
    entry.size = text(item, "size", 32);
    entry.bytes = sizeBytes(entry.size);
    const json_t* year = json_object_get(item, "year");
    if (json_is_integer(year) && json_integer_value(year) >= 1900 && json_integer_value(year) <= 2999)
        entry.year = static_cast<int>(json_integer_value(year));
    entry.cover = text(item, "cover", kMaxUrl + 1);
    if (!validUrl(entry.cover)) entry.cover.clear();
    entry.titleId = titleIdOf(text(item, "title_id", 32));
    if (const json_t* topic = json_object_get(item, "topic_id"); json_is_string(topic))
        entry.topic = topicOf(text(item, "topic_id", 32));
    else if (json_is_integer(topic) && json_integer_value(topic) > 0)
        entry.topic = static_cast<uint64_t>(json_integer_value(topic));
    entry.seeders = countOf(item, {"seeders", "seeds"});
    if (entry.seeders < 0) entry.seeders = countOf(item, {"peers", "peer_count"});
    entry.leechers = countOf(item, {"leechers", "leeches"});
    entry.latestVersion = versionOf(item, "latest_version");
    // Leechers alone say nothing of the sources: not shown as a count.
    if (entry.seeders < 0) entry.leechers = -1;
    const std::vector<std::string> genre = list(item, "genre", kMaxListItems, 64);
    const std::string developer = text(item, "developer", kMaxField);
    const std::string publisher = text(item, "publisher", kMaxField);
    entry.key = searchKey(entry.title, developer, publisher, genre, written);
    if (!details) return true;
    if (hasMagnet) details->magnet = json_string_value(magnet);
    details->genre = genre;
    details->developer = developer;
    details->publisher = publisher;
    details->interfaceLang = list(item, "interface_lang", kMaxListItems, 64);
    details->voiceLang = list(item, "voice_lang", kMaxListItems, 64);
    details->performance = text(item, "performance", kMaxField);
    details->description = text(item, "description", kMaxDescription, true);
    details->screenshots = list(item, "screenshots", kMaxScreenshots, kMaxUrl + 1, true);
    details->updates = updatesOf(item);
    details->dlcs = dlcsOf(item);
    // Its info dictionary is only the magnet's: checked against its info hash.
    if (hasMagnet) readInfoDict(item, link, *details);
    return true;
}

// The title an entry is ordered by: the first line of its key.
std::string_view titleKey(const Entry& entry) {
    return std::string_view(entry.key).substr(0, entry.key.find('\n'));
}

// Puts the entries in title order, equal titles sharing one rank.
void rankByTitle(std::vector<Entry>& entries) {
    std::vector<uint32_t> order(entries.size());
    for (uint32_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&entries](uint32_t a, uint32_t b) {
        return titleKey(entries[a]) < titleKey(entries[b]);
    });
    std::vector<Entry> sorted;
    sorted.reserve(order.size());
    for (uint32_t i : order) {
        Entry& entry = entries[i];
        entry.rank = sorted.empty() ? 0
                     : sorted.back().rank + (titleKey(sorted.back()) == titleKey(entry) ? 0 : 1);
        sorted.push_back(std::move(entry));
    }
    entries = std::move(sorted);
}

// Reads a JSON list a piece at a time. It finds where each element ends (a
// comma or the closing bracket outside any text or nested value) and gives the
// element alone to the JSON parser: one entry in memory at a time.
class Scanner {
  public:
    explicit Scanner(Catalog& out) : out_(out), link_(std::make_unique<magnet_t>()) { out_ = Catalog{}; }

    // False: stop, problem() says why.
    bool feed(const char* data, size_t size) {
        size_t from = 0;  // where the element's bytes of this piece begin
        for (size_t i = 0; i < size; i++, at_++) {
            const unsigned char c = static_cast<unsigned char>(data[i]);
            const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
            switch (state_) {
            case State::Start:
                if (space) break;
                // A UTF-8 byte order mark before the list.
                if (at_ < 3 && c == static_cast<unsigned char>("\xEF\xBB\xBF"[at_])) break;
                if (c != '[') {
                    // JSON of another shape, or not JSON at all.
                    const bool json = c == '{' || c == '"' || c == '-' || (c >= '0' && c <= '9') || c == 't' ||
                                      c == 'f' || c == 'n';
                    return fail(json ? Problem::NotList : Problem::NotJson);
                }
                state_ = State::Next;
                break;
            case State::Next:
                if (space) break;
                if (c == ']') {
                    if (expect_) return fail(Problem::NotJson);  // a comma with nothing after
                    state_ = State::After;
                    break;
                }
                if (c == ',') return fail(Problem::NotJson);
                expect_ = false;
                state_ = State::In;
                element_.clear();
                over_ = text_ = escape_ = false;
                depth_ = 0;
                offset_ = at_;
                from = i;
                [[fallthrough]];
            case State::In:
                if (text_) {
                    if (escape_) escape_ = false;
                    else if (c == '\\') escape_ = true;
                    else if (c == '"') text_ = false;
                } else if (c == '"') {
                    text_ = true;
                } else if (c == '{' || c == '[') {
                    // Deeper than any entry: never handed to the JSON parser, which recurses.
                    if (++depth_ > kMaxDepth) {
                        over_ = true;
                        element_.clear();
                    }
                } else if (c == '}') {
                    if (depth_-- == 0) return fail(Problem::NotJson);
                } else if ((c == ']' || c == ',') && depth_ == 0) {
                    take(data + from, i - from);
                    if (!end()) return false;
                    state_ = c == ',' ? State::Next : State::After;
                    // A comma promises one more.
                    expect_ = c == ',';
                } else if (c == ']') {
                    depth_--;
                }
                break;
            case State::After:
                if (!space) return fail(Problem::NotJson);
                break;
            }
        }
        if (state_ == State::In) take(data + from, size - from);
        return true;
    }

    // After the last piece: the entries in title order.
    Problem finish() {
        if (problem_ != Problem::None) return problem_;
        // The list did not close: the file was cut.
        if (state_ != State::After) return fail(Problem::NotJson), problem_;
        rankByTitle(out_.entries);
        return Problem::None;
    }

    Problem problem() const { return problem_; }

  private:
    enum class State { Start, Next, In, After };

    Catalog& out_;
    std::unique_ptr<magnet_t> link_;
    std::unordered_set<std::string> seen_;
    State state_ = State::Start;
    Problem problem_ = Problem::None;
    uint64_t at_ = 0, offset_ = 0;
    size_t elements_ = 0;
    std::string element_;
    bool expect_ = false, over_ = false, text_ = false, escape_ = false;
    int depth_ = 0;

    bool fail(Problem problem) {
        problem_ = problem;
        out_ = Catalog{};
        return false;
    }

    void take(const char* data, size_t size) {
        if (over_) return;
        if (element_.size() + size > kMaxEntryBytes) {
            over_ = true;
            element_.clear();
        } else {
            element_.append(data, size);
        }
    }

    // The element is whole: an entry, or one more to count.
    bool end() {
        // Too long or too deep to be an entry, or past the ceiling: not even interpreted.
        // A file of millions of things that are not entries is only counted too.
        if (over_ || out_.entries.size() >= kMaxEntries || elements_++ >= 4 * kMaxEntries) {
            out_.ignored++;
            return true;
        }
        json_t* item = json_loadb(element_.data(), element_.size(), JSON_DECODE_ANY, nullptr);
        if (!item) return fail(Problem::NotJson);
        Entry entry;
        // Without a magnet there is no id to tell a repeat by: each is kept.
        const bool usable =
            readEntry(item, link_.get(), entry, nullptr) && (entry.id.empty() || seen_.insert(entry.id).second);
        json_decref(item);
        if (!usable) {
            out_.ignored++;
            return true;
        }
        entry.offset = offset_;
        entry.length = static_cast<uint32_t>(at_ - offset_);
        out_.entries.push_back(std::move(entry));
        return true;
    }
};

bool detailsOf(const char* data, size_t size, const Entry& entry, Details& out) {
    json_t* item = json_loadb(data, size, JSON_DECODE_ANY, nullptr);
    if (!item) return false;
    auto link = std::make_unique<magnet_t>();
    Entry read;
    Details details;
    // Without an id, the title tells whether this is still the same entry.
    const bool same = readEntry(item, link.get(), read, &details) && read.id == entry.id &&
                      (!entry.id.empty() || read.title == entry.title);
    json_decref(item);
    if (same) out = std::move(details);
    return same;
}

}  // namespace

Problem parse(const std::string& text, Catalog& out) {
    Scanner scanner(out);
    if (text.size() > kMaxBytes) {
        out = Catalog{};
        return Problem::TooLarge;
    }
    scanner.feed(text.data(), text.size());
    return scanner.finish();
}

Problem parseFile(const std::string& path, Catalog& out) {
    Scanner scanner(out);
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    if (!in) return Problem::Unreadable;
    std::vector<char> piece(64 * 1024);
    uint64_t total = 0;
    while (in.read(piece.data(), static_cast<std::streamsize>(piece.size())) || in.gcount() > 0) {
        const size_t got = static_cast<size_t>(in.gcount());
        total += got;
        if (total > kMaxBytes) {
            out = Catalog{};
            return Problem::TooLarge;
        }
        if (!scanner.feed(piece.data(), got)) break;
    }
    if (in.bad()) {
        out = Catalog{};
        return Problem::Unreadable;
    }
    return scanner.finish();
}

bool readDetails(const std::string& path, const Entry& entry, Details& out) {
    if (entry.length == 0 || entry.length > kMaxEntryBytes) return false;
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    std::string element(entry.length, '\0');
    if (!in || !in.seekg(static_cast<std::streamoff>(entry.offset)) ||
        !in.read(element.data(), static_cast<std::streamsize>(element.size())))
        return false;
    return detailsOf(element.data(), element.size(), entry, out);
}

bool detailsIn(const std::string& text, const Entry& entry, Details& out) {
    return entry.offset <= text.size() && entry.length <= text.size() - entry.offset &&
           detailsOf(text.data() + entry.offset, entry.length, entry, out);
}

std::string folder() { return std::string(emu::kDataRoot) + "/library"; }
std::string userFile() { return folder() + "/library.json"; }
std::string settingsFile() { return folder() + "/settings.json"; }

Store::Store(std::string folder) : folder_(std::move(folder)) {}

namespace {

const char* const kSorts[] = {"title",          "title-desc",      "year-new",   "year-old",    "size-big",
                              "size-small",     "installed-last",  "installed-first", "fits-first", "sources-most"};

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

// What a download that was cut left beside the copy.
void removeParts(const std::string& cacheFile) {
    std::error_code ec;
    const fs::path file = emu::fromUtf8(cacheFile);
    const std::string name = file.filename().string() + ".";
    std::vector<fs::path> parts;
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".part" && it->path().filename().string().rfind(name, 0) == 0)
            parts.push_back(it->path());
    for (const fs::path& part : parts) fs::remove(part, ec);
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
    if (url != this->url()) {
        std::error_code ec;
        for (const std::string& path : {cacheFile(), cacheFile() + ".old", cacheUrlFile(), cacheUrlFile() + ".old"})
            fs::remove(emu::fromUtf8(path), ec);
        removeParts(cacheFile());
    }
    json_t* root = readSettings(folder_ + "/settings.json");
    json_object_set_new(root, "url", json_string(url.c_str()));
    return writeSettings(folder_ + "/settings.json", root);
}

std::string Store::statsUrl() const {
    json_t* root = readSettings(folder_ + "/settings.json");
    const json_t* value = json_object_get(root, "stats_url");
    std::string url = json_is_string(value) ? json_string_value(value) : "";
    json_decref(root);
    return validUrl(url) ? url : std::string();
}

bool Store::setStatsUrl(const std::string& url) {
    if (!url.empty() && !validUrl(url)) return false;
    if (url != statsUrl()) {
        std::error_code ec;
        for (const std::string& path : {statsCacheFile(), statsCacheFile() + ".old", statsCacheUrlFile(),
                                        statsCacheUrlFile() + ".old"})
            fs::remove(emu::fromUtf8(path), ec);
        removeParts(statsCacheFile());
    }
    json_t* root = readSettings(folder_ + "/settings.json");
    json_object_set_new(root, "stats_url", json_string(url.c_str()));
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
    prefs.updatesOnly = json_is_true(json_object_get(root, "updates_only"));
    const json_t* few = json_object_get(root, "hide_few");
    if (json_is_integer(few) && json_integer_value(few) >= 0 && json_integer_value(few) <= kMaxHideFew)
        prefs.hideFew = static_cast<int>(json_integer_value(few));
    json_decref(root);
    return prefs;
}

bool updateAvailable(const Entry& entry, bool installed, const InstalledVersions& versions) {
    if (!installed || entry.titleId == 0 || entry.latestVersion == 0) return false;
    const auto found = versions.find(entry.titleId | kUpdateBit);
    const uint32_t current = found == versions.end() ? 0 : found->second;
    return current < entry.latestVersion;
}

bool Store::setPrefs(const Prefs& prefs) {
    json_t* root = readSettings(folder_ + "/settings.json");
    json_object_set_new(root, "view", json_string(prefs.grid ? "grid" : "list"));
    json_object_set_new(root, "sort", json_string(kSorts[static_cast<size_t>(prefs.sort)]));
    json_object_set_new(root, "fits_only", json_boolean(prefs.fitsOnly));
    json_object_set_new(root, "updates_only", json_boolean(prefs.updatesOnly));
    json_object_set_new(root, "hide_few", json_integer(std::clamp(prefs.hideFew, 0, kMaxHideFew)));
    return writeSettings(folder_ + "/settings.json", root);
}

std::string Store::cardStamp() const {
    std::error_code ec;
    const fs::path path = emu::fromUtf8(userFile());
    const auto size = fs::file_size(path, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(path, ec);
    return ec ? std::string() : std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

Loaded Store::load(bool refresh, const Fetch& fetch) const {
    Loaded loaded;
    const std::string address = url();
    std::error_code ec;
    if (!address.empty()) {
        loaded.source = Source::Url;
        loaded.file = cacheFile();
        const fs::path cache = emu::fromUtf8(cacheFile()), old = emu::fromUtf8(cacheFile() + ".old");
        // A swap that was cut between its two renames left the copy under the other name.
        if (!fs::exists(cache, ec) && fs::exists(old, ec)) fs::rename(old, cache, ec);
        // The copy of another address is not this library; a damaged one is no copy.
        bool tooLarge = false;
        std::string keptOf;
        const bool mine = readFile(cacheUrlFile(), keptOf, kMaxUrl, tooLarge) && keptOf == address;
        const auto kept = [&] { return mine && parseFile(cacheFile(), loaded.catalog) == Problem::None; };
        if (!refresh && kept()) {
            loaded.readAt = modified(cacheFile());
            return loaded;
        }
        // Downloaded beside the copy and read from there: the copy stays until the new one is good.
        // Each download has a file of its own, so two at once do not write over each other;
        // what an older one left goes now.
        static std::atomic<unsigned> downloads{0};
        const std::string part = cacheFile() + "." + std::to_string(++downloads) + ".part";
        fs::create_directories(cache.parent_path(), ec);
        removeParts(cacheFile());
        Catalog fresh;
        loaded.problem = fetch ? fetch(address, part) : Problem::Network;
        if (loaded.problem == Problem::None) loaded.problem = parseFile(part, fresh);
        // The address was changed meanwhile: this is not the library any more.
        if (loaded.problem == Problem::None && url() != address) loaded.problem = Problem::Network;
        if (loaded.problem == Problem::None) {
            // The card renames onto no existing file, so the copy steps aside first and
            // goes only when the new one has its name: cut at any point, one of them is there.
            fs::remove(old, ec);
            fs::rename(cache, old, ec);
            fs::rename(emu::fromUtf8(part), cache, ec);
            if (ec) {
                // The card refused: the old copy back, and this one shown from where it was downloaded.
                loaded.file = part;
                if (!fs::exists(cache, ec)) fs::rename(old, cache, ec);
            } else {
                fs::remove(old, ec);
                writeFile(cacheUrlFile(), address);
            }
            loaded.catalog = std::move(fresh);
            loaded.readAt = std::time(nullptr);
            return loaded;
        }
        fs::remove(emu::fromUtf8(part), ec);
        if (refresh && kept()) {
            loaded.readAt = modified(cacheFile());
            loaded.stale = true;
        } else {
            loaded.catalog = Catalog{};
        }
        return loaded;
    }
    loaded.stamp = cardStamp();
    if (loaded.stamp.empty()) return loaded;
    loaded.source = Source::Card;
    loaded.file = userFile();
    loaded.problem = parseFile(userFile(), loaded.catalog);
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

uint64_t Store::trimImages(uint64_t most) const {
    struct Kept {
        fs::path path;
        fs::file_time_type time;
        uint64_t size;
    };
    std::vector<Kept> files;
    uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(emu::fromUtf8(folder_ + "/cache/images"), ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code failed;
        const uint64_t size = it->is_regular_file(failed) ? it->file_size(failed) : 0;
        if (failed) continue;
        files.push_back({it->path(), it->last_write_time(failed), size});
        total += size;
    }
    std::sort(files.begin(), files.end(), [](const Kept& a, const Kept& b) { return a.time < b.time; });
    for (size_t i = 0; i < files.size() && total > most; i++)
        if (fs::remove(files[i].path, ec)) total -= files[i].size;
    return total;
}

SourcesById Store::sources() const {
    SourcesById out;
    std::string body;
    bool tooLarge = false;
    if (!readFile(folder_ + "/cache/sources.json", body, 4 * 1024 * 1024, tooLarge)) return out;
    json_t* root = json_loadb(body.data(), body.size(), 0, nullptr);
    const char* id;
    json_t* value;
    json_object_foreach(root, id, value) {
        // [seeders, leechers, downloads, asked at, peers]; the peers are newer: four is fine.
        const size_t size = json_is_array(value) ? json_array_size(value) : 0;
        if ((size != 4 && size != 5) || strlen(id) != 40) continue;
        long long n[5] = {0, 0, 0, 0, -1};
        bool good = true;
        for (size_t i = 0; i < size; i++) {
            const json_t* item = json_array_get(value, i);
            good = good && json_is_integer(item);
            n[i] = good ? json_integer_value(item) : 0;
        }
        if (!good || n[3] <= 0) continue;
        const auto count = [](long long v) { return static_cast<int>(std::clamp<long long>(v, -1, INT32_MAX)); };
        out[id] = {count(n[0]), count(n[1]), count(n[2]), static_cast<std::time_t>(n[3]), count(n[4])};
    }
    json_decref(root);
    return out;
}

size_t addFileGames(Catalog& catalog, const std::vector<std::pair<uint64_t, std::string>>& games) {
    std::vector<Entry>& entries = catalog.entries;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [](const Entry& e) { return e.fileOnly; }),
                  entries.end());
    // The bases the catalog has, as library::files::baseOf gives them: a base, an update
    // (low bits 0x800) and a DLC (low bits 0x001..0x7FF) of one.
    std::unordered_set<uint64_t> known;
    for (const Entry& entry : entries) {
        const uint64_t low = entry.titleId & 0xFFF;
        if (low == 0)
            known.insert(entry.titleId);
        else if (low == 0x800)
            known.insert(entry.titleId & ~0xFFFull);
        else if (low < 0x800)
            known.insert((entry.titleId & ~0xFFFull) ^ 0x1000ull);
    }
    size_t added = 0;
    for (const auto& [base, title] : games) {
        if (base == 0 || known.count(base) || entries.size() >= kMaxEntries) continue;
        Entry entry;
        entry.fileOnly = true;
        entry.titleId = base;
        entry.title = cleanTitle(title);
        if (entry.title.empty()) entry.title = title;
        entry.key = searchKey(entry.title, "", "", {});
        known.insert(base);
        entries.push_back(std::move(entry));
        added++;
    }
    rankByTitle(entries);
    return added;
}

bool Store::setSources(const SourcesById& all) const {
    std::vector<std::pair<std::string, Sources>> kept(all.begin(), all.end());
    if (kept.size() > kMaxSources) {
        std::nth_element(kept.begin(), kept.begin() + kMaxSources, kept.end(),
                         [](const auto& a, const auto& b) { return a.second.at > b.second.at; });
        kept.resize(kMaxSources);
    }
    json_t* root = json_object();
    for (const auto& [id, one] : kept)
        json_object_set_new(root, id.c_str(),
                            json_pack("[iiiIi]", one.seeders, one.leechers, one.downloads,
                                      static_cast<json_int_t>(one.at), one.peers));
    char* dumped = json_dumps(root, JSON_COMPACT);
    json_decref(root);
    const bool saved = dumped && writeFile(folder_ + "/cache/sources.json", dumped);
    free(dumped);
    return saved;
}

}  // namespace library
