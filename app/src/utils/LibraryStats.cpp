//
//  LibraryStats.cpp
//  Equinox
//

#include "LibraryStats.hpp"

#include "emu/PathUtf8.hpp"

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <system_error>

namespace fs = std::filesystem;

namespace library {

namespace {

// The file is read once, in order, with no tree of it in memory: only the
// map of what it says. Flat as it is ({"id": {"seeds": n, "leeches": n}}),
// any other value is skipped whole.
class Reader {
  public:
    Reader(const char* at, const char* end) : at_(at), end_(end) {}

    Problem read(StatsByTopic& out) {
        space();
        if (at_ == end_) return Problem::NotJson;
        if (*at_ != '{') return skip(0) && done() ? Problem::NotList : Problem::NotJson;
        at_++;
        space();
        if (take('}')) return done() ? Problem::None : Problem::NotJson;
        while (true) {
            std::string key;
            bool plain = false;
            if (!string(&key, &plain)) return Problem::NotJson;
            space();
            if (!take(':')) return Problem::NotJson;
            space();
            const uint64_t topic = plain ? topicOf(key) : 0;
            if (topic != 0 && at_ != end_ && *at_ == '{') {
                Swarm swarm;
                if (!swarmOf(swarm)) return Problem::NotJson;
                if (swarm.seeds >= 0) out[topic] = swarm;
            } else if (!skip(0)) {
                return Problem::NotJson;
            }
            space();
            if (take(',')) {
                space();
                continue;
            }
            if (take('}')) return done() ? Problem::None : Problem::NotJson;
            return Problem::NotJson;
        }
    }

  private:
    static constexpr int kMaxDepth = 32;
    const char* at_;
    const char* end_;

    void space() {
        while (at_ != end_ && (*at_ == ' ' || *at_ == '\n' || *at_ == '\r' || *at_ == '\t')) at_++;
    }
    bool take(char c) {
        if (at_ == end_ || *at_ != c) return false;
        at_++;
        return true;
    }
    bool done() {
        space();
        return at_ == end_;
    }
    // A string; `plain`: it had no escape, and is kept in `out` (at most 32 bytes).
    bool string(std::string* out, bool* plain) {
        if (!take('"')) return false;
        bool escaped = false;
        const char* from = at_;
        while (at_ != end_ && *at_ != '"') {
            if (static_cast<unsigned char>(*at_) < 0x20) return false;
            if (*at_ == '\\') {
                escaped = true;
                if (++at_ == end_) return false;
            }
            at_++;
        }
        if (at_ == end_) return false;
        if (plain) *plain = !escaped && at_ - from <= 32;
        if (out && !escaped && at_ - from <= 32) out->assign(from, at_);
        at_++;
        return true;
    }
    // A number as it is written: digits, sign, point, exponent.
    bool number(std::string* out) {
        const char* from = at_;
        while (at_ != end_ && (std::isdigit(static_cast<unsigned char>(*at_)) || *at_ == '-' || *at_ == '+' ||
                               *at_ == '.' || *at_ == 'e' || *at_ == 'E'))
            at_++;
        if (at_ == from) return false;
        if (out) out->assign(from, at_);
        return true;
    }
    bool word(const char* w) {
        const size_t n = std::strlen(w);
        if (static_cast<size_t>(end_ - at_) < n || std::strncmp(at_, w, n) != 0) return false;
        at_ += n;
        return true;
    }
    bool skip(int depth) {
        if (depth > kMaxDepth || at_ == end_) return false;
        const char c = *at_;
        if (c == '"') return string(nullptr, nullptr);
        if (c == '{' || c == '[') {
            const char close = c == '{' ? '}' : ']';
            at_++;
            space();
            if (take(close)) return true;
            while (true) {
                if (c == '{') {
                    if (!string(nullptr, nullptr)) return false;
                    space();
                    if (!take(':')) return false;
                    space();
                }
                if (!skip(depth + 1)) return false;
                space();
                if (take(',')) {
                    space();
                    continue;
                }
                return take(close);
            }
        }
        if (c == 't') return word("true");
        if (c == 'f') return word("false");
        if (c == 'n') return word("null");
        return number(nullptr);
    }
    // 0 to 2147483647 as a whole number, a whole real, or up to 10 digits in a string; -1 else.
    bool count(int32_t& out) {
        out = -1;
        std::string text;
        if (at_ != end_ && *at_ == '"') {
            bool plain = false;
            if (!string(&text, &plain)) return false;
            if (plain && !text.empty() && text.size() <= 10 && text.find_first_not_of("0123456789") == std::string::npos) {
                const long long n = std::stoll(text);
                if (n <= std::numeric_limits<int32_t>::max()) out = static_cast<int32_t>(n);
            }
            return true;
        }
        if (at_ == end_ || !(std::isdigit(static_cast<unsigned char>(*at_)) || *at_ == '-')) return skip(1);
        if (!number(&text)) return false;
        if (text.size() > 40) return true;
        char* rest = nullptr;
        const double d = std::strtod(text.c_str(), &rest);
        if (rest && *rest == '\0' && d >= 0 && d <= 2147483647.0 && d == static_cast<double>(static_cast<long long>(d)))
            out = static_cast<int32_t>(d);
        return true;
    }
    bool swarmOf(Swarm& swarm) {
        if (!take('{')) return false;
        space();
        if (take('}')) return true;
        while (true) {
            std::string key;
            bool plain = false;
            if (!string(&key, &plain)) return false;
            space();
            if (!take(':')) return false;
            space();
            if (plain && key == "seeds") {
                if (!count(swarm.seeds)) return false;
            } else if (plain && key == "leeches") {
                if (!count(swarm.leeches)) return false;
            } else if (!skip(1)) {
                return false;
            }
            space();
            if (take(',')) {
                space();
                continue;
            }
            return take('}');
        }
    }
};

// The file whole, sized to it: at most `limit`.
bool readText(const std::string& path, std::string& out, size_t limit, bool& tooLarge) {
    tooLarge = false;
    std::error_code ec;
    const auto size = fs::file_size(emu::fromUtf8(path), ec);
    if (ec) return false;
    if (size > limit) {
        tooLarge = true;
        return false;
    }
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    if (!in) return false;
    out.resize(static_cast<size_t>(size));
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    if (in.bad() || static_cast<size_t>(in.gcount()) != out.size()) return false;
    return true;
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

uint64_t topicOf(const std::string& digits) {
    if (digits.empty() || digits.size() > 19 || digits.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(digits);
}

Problem parseStats(const std::string& text, StatsByTopic& out) {
    out.clear();
    // A file saved by hand often starts with a UTF-8 byte order mark: not JSON, and not a reason to refuse it.
    const size_t bom = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    Reader reader(text.data() + bom, text.data() + text.size());
    const Problem problem = reader.read(out);
    if (problem != Problem::None) out.clear();
    return problem;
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
    const fs::path cache = emu::fromUtf8(cacheFile), old = emu::fromUtf8(cacheFile + ".old");
    // A swap that was cut between its two renames left the copy under the other name.
    if (!fs::exists(cache, ec) && fs::exists(old, ec)) fs::rename(old, cache, ec);
    std::string keptOf;
    bool tooLarge = false;
    const bool mine = readText(store.statsCacheUrlFile(), keptOf, kMaxUrl, tooLarge) && keptOf == address;
    const std::time_t keptAt = mine ? modifiedAt(cacheFile) : 0;
    const auto kept = [&] { return mine && parseStatsFile(cacheFile, loaded.stats) == Problem::None; };
    // A copy dated after now (a clock set wrong) is not taken as fresh.
    if (!refresh && keptAt > 0 && now >= keptAt && now - keptAt < kStatsEvery && kept()) {
        loaded.readAt = keptAt;
        return loaded;
    }
    // Downloaded beside the copy, read from there; the copy stays until the new one is good.
    static std::atomic<unsigned> downloads{0};
    const std::string part = cacheFile + "." + std::to_string(++downloads) + ".part";
    fs::create_directories(cache.parent_path(), ec);
    removeParts(cacheFile);
    StatsByTopic fresh;
    loaded.problem = fetch ? fetch(address, part) : Problem::Network;
    if (loaded.problem == Problem::None) loaded.problem = parseStatsFile(part, fresh);
    // The address was changed meanwhile: these are not its statistics.
    if (loaded.problem == Problem::None && store.statsUrl() != address) loaded.problem = Problem::Network;
    if (loaded.problem == Problem::None) {
        // The address first: the copy is always of the one written (another
        // address deletes it), and a copy whose address was not written is
        // only downloaded again.
        writeText(store.statsCacheUrlFile(), address);
        fs::remove(old, ec);
        fs::rename(cache, old, ec);
        ec.clear();
        fs::rename(emu::fromUtf8(part), cache, ec);
        if (ec) {
            if (!fs::exists(cache, ec)) fs::rename(old, cache, ec);
            fs::remove(emu::fromUtf8(part), ec);
        } else {
            fs::remove(old, ec);
        }
        loaded.stats = std::move(fresh);
        loaded.readAt = now;
        return loaded;
    }
    fs::remove(emu::fromUtf8(part), ec);
    loaded.stats.clear();
    // An older copy stands in a while, not for ever: past kStatsStale its
    // counts are not shown as if they were current, and the trackers are asked.
    if (keptAt > 0 && now >= keptAt && now - keptAt < kStatsStale && kept()) {
        loaded.readAt = keptAt;
        loaded.stale = true;
    } else {
        loaded.stats.clear();
    }
    return loaded;
}

}  // namespace library
