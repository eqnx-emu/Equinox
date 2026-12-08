//
//  PcSaves.cpp
//  Equinox
//

#include "PcSaves.hpp"

#include "emu/PathUtf8.hpp"

#include <mbedtls/sha256.h>
#include <mbedtls/version.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

namespace fs = std::filesystem;

namespace pcsaves {

const char* const kSaves = "saves";
const char* const kStates = "states";

namespace {

int shaStart(mbedtls_sha256_context* c) {
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    return mbedtls_sha256_starts(c, 0);
#else
    return mbedtls_sha256_starts_ret(c, 0);
#endif
}

int shaUpdate(mbedtls_sha256_context* c, const unsigned char* data, size_t len) {
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    return mbedtls_sha256_update(c, data, len);
#else
    return mbedtls_sha256_update_ret(c, data, len);
#endif
}

int shaFinish(mbedtls_sha256_context* c, unsigned char out[32]) {
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    return mbedtls_sha256_finish(c, out);
#else
    return mbedtls_sha256_finish_ret(c, out);
#endif
}

std::string unescape(std::string_view text) {
    static constexpr std::pair<std::string_view, char> names[] = {
        {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        bool named = false;
        if (text[i] == '&') {
            for (const auto& [name, c] : names)
                if (text.substr(i, name.size()) == name) {
                    out += c;
                    i += name.size();
                    named = true;
                    break;
                }
            // Numeric ones: &#NN; or &#xNN; (only ASCII ever comes as one).
            if (!named && text.substr(i, 2) == "&#") {
                const size_t end = text.find(';', i);
                if (end != std::string_view::npos && end - i <= 8) {
                    const bool hex = i + 2 < end && (text[i + 2] == 'x' || text[i + 2] == 'X');
                    const std::string digits(text.substr(i + (hex ? 3 : 2), end - i - (hex ? 3 : 2)));
                    const long code = std::strtol(digits.c_str(), nullptr, hex ? 16 : 10);
                    if (code > 0 && code < 128) {
                        out += (char)code;
                        i = end + 1;
                        named = true;
                    }
                }
            }
        }
        if (!named)
            out += text[i++];
    }
    return out;
}

uint64_t number(const std::string& text) { return text.empty() ? 0 : std::strtoull(text.c_str(), nullptr, 10); }

int64_t mtimeOf(const fs::path& file) {
    std::error_code ec;
    const auto when = fs::last_write_time(file, ec);
    if (ec)
        return 0;
    // file_time_type's clock has no portable epoch: go through now().
    const auto sys = std::chrono::system_clock::now() +
                     std::chrono::duration_cast<std::chrono::system_clock::duration>(
                         when - fs::file_time_type::clock::now());
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

bool cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

}  // namespace

// MARK: - Words of the protocol

// The text of each <tag>...</tag> inside `body`, in order.
std::vector<std::string_view> blocks(std::string_view body, std::string_view tag) {
    std::vector<std::string_view> out;
    const std::string open = "<" + std::string(tag) + ">", close = "</" + std::string(tag) + ">";
    size_t at = 0;
    while ((at = body.find(open, at)) != std::string_view::npos) {
        const size_t start = at + open.size();
        const size_t end = body.find(close, start);
        if (end == std::string_view::npos)
            break;
        out.push_back(body.substr(start, end - start));
        at = end + close.size();
    }
    return out;
}

std::string field(std::string_view block, std::string_view tag) {
    const auto found = blocks(block, tag);
    return found.empty() ? std::string() : unescape(found.front());
}

std::string encode(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::string query(const std::string& kind, const std::string& console, const std::string& path) {
    std::string q = "kind=" + encode(kind) + "&console=" + encode(console);
    if (!path.empty())
        q += "&path=" + encode(path);
    return q;
}

bool validConsole(const std::string& console) {
    return !console.empty() && console.size() <= 32 && std::all_of(console.begin(), console.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

bool validPath(const std::string& whole) {
    std::string_view path = whole;
    if (path.empty() || path.size() > 512)
        return false;
    int parts = 0;
    while (true) {
        const size_t end = path.find('/');
        const std::string_view part = path.substr(0, end);
        if (part.empty() || part == "." || part == ".." || part.size() > kMaxName || ++parts > 8)
            return false;
        if (part.back() == ' ' || part.back() == '.')
            return false;
        for (const unsigned char c : part)
            if (c < 0x20 || c == 0x7F || std::string_view("\\:<>\"|?*").find((char)c) != std::string_view::npos)
                return false;
        std::string stem(part.substr(0, part.find('.')));
        for (char& c : stem)
            c = (char)std::toupper((unsigned char)c);
        static constexpr std::array<std::string_view, 4> devices{"CON", "PRN", "AUX", "NUL"};
        const bool numbered = stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
                              std::isdigit((unsigned char)stem[3]);
        if (numbered || std::find(devices.begin(), devices.end(), stem) != devices.end())
            return false;
        if (end == std::string_view::npos)
            return true;
        path.remove_prefix(end + 1);
    }
}

long xmlStatus(const std::string& body) {
    if (body.find("<root") == std::string::npos)
        return 0;
    const std::string key = "status_code=\"";
    const size_t at = body.find(key);
    return at == std::string::npos ? 0 : std::strtol(body.c_str() + at + key.size(), nullptr, 10);
}

bool parseCaps(const std::string& body, Caps& caps) {
    caps = Caps{};
    caps.saves = field(body, "saves") == "1";
    if (const uint64_t chunk = number(field(body, "max_chunk")))
        caps.maxChunk = std::min(chunk, kChunk);
    if (const uint64_t most = number(field(body, "max_file")))
        caps.maxFile = std::min(most, kMaxFile);
    caps.versions = (int)number(field(body, "versions"));
    caps.outbox = field(body, "outbox") == "1";
    caps.outboxChunk = number(field(body, "outbox_chunk"));
    return caps.saves;
}

std::vector<Entry> parseList(const std::string& body) {
    std::vector<Entry> out;
    for (const std::string_view block : blocks(body, "file")) {
        Entry e;
        e.path = field(block, "path");
        e.size = number(field(block, "size"));
        e.mtime = std::strtoll(field(block, "mtime").c_str(), nullptr, 10);
        e.sha256 = field(block, "sha256");
        e.versions = (int)number(field(block, "versions"));
        if (!e.path.empty())
            out.push_back(std::move(e));
    }
    return out;
}

std::vector<Version> parseVersions(const std::string& body) {
    std::vector<Version> out;
    for (const std::string_view block : blocks(body, "version")) {
        Version v{field(block, "id"), number(field(block, "size")), field(block, "sha256")};
        if (!v.id.empty())
            out.push_back(std::move(v));
    }
    return out;
}

uint64_t parseReceived(const std::string& body) { return number(field(body, "received")); }

bool parseChanged(const std::string& body) { return field(body, "changed") == "1"; }

// MARK: - Files here

std::string sha256File(const std::string& path, const std::atomic<bool>* cancel) {
    std::ifstream in(emu::fromUtf8(path), std::ios::binary);
    if (!in)
        return "";
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = shaStart(&ctx) == 0;
    std::vector<char> buffer(64 * 1024);
    while (ok && in) {
        if (cancelled(cancel))
            ok = false;  // a stop: no hash
        if (!ok)
            break;
        in.read(buffer.data(), (std::streamsize)buffer.size());
        const std::streamsize n = in.gcount();
        if (n > 0)
            ok = shaUpdate(&ctx, (const unsigned char*)buffer.data(), (size_t)n) == 0;
    }
    if (in.bad())
        ok = false;
    unsigned char digest[32];
    if (ok)
        ok = shaFinish(&ctx, digest) == 0;
    mbedtls_sha256_free(&ctx);
    if (!ok)
        return "";
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (unsigned char b : digest) {
        out += hex[b >> 4];
        out += hex[b & 15];
    }
    return out;
}

std::vector<Entry> scan(const std::string& dir, uint64_t maxFile, int* skipped, const std::atomic<bool>* cancel) {
    std::vector<Entry> out;
    std::error_code ec;
    const fs::path base = emu::fromUtf8(dir);
    if (!fs::is_directory(base, ec))
        return out;
    fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        if (cancelled(cancel))
            return out;
        const std::string name = emu::toUtf8(it->path().filename());
        if (!name.empty() && name[0] == '.') {
            if (it->is_directory(ec))
                it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec))
            continue;
        if (name.size() >= 13 && name.compare(name.size() - 13, 13, ".restore.part") == 0)
            continue;  // a restore that stopped half way
        Entry e;
        e.path = emu::toUtf8(it->path().lexically_relative(base));
        std::replace(e.path.begin(), e.path.end(), '\\', '/');
        e.size = it->file_size(ec);
        if (ec || !validPath(e.path) || e.size > maxFile) {
            ec.clear();
            if (skipped)
                ++*skipped;
            continue;
        }
        e.mtime = mtimeOf(it->path());
        e.sha256 = sha256File(emu::toUtf8(it->path()), cancel);
        if (cancelled(cancel))
            return out;
        if (e.sha256.empty()) {
            if (skipped)
                ++*skipped;
            continue;
        }
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    return out;
}

std::vector<Entry> changed(const std::vector<Entry>& local, const std::vector<Entry>& remote) {
    std::vector<Entry> out;
    for (const Entry& here : local) {
        const auto there = std::find_if(remote.begin(), remote.end(),
                                        [&](const Entry& r) { return r.path == here.path; });
        if (there == remote.end() || there->sha256 != here.sha256 || there->size != here.size)
            out.push_back(here);
    }
    return out;
}

bool due(int64_t last, int64_t now) { return now < last || now - last >= kDailyGap; }

std::string stamp(std::time_t when) {
    char text[32];
    std::strftime(text, sizeof text, "%Y%m%d-%H%M%S", std::localtime(&when));
    return text;
}

namespace {

bool writePending(const std::string& file, const Pending& p) {
    std::error_code ec;
    const fs::path where = emu::fromUtf8(file);
    if (p.empty()) {
        fs::remove(where, ec);
        return !ec;
    }
    fs::create_directories(where.parent_path(), ec);
    fs::path tmp = where;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (p.all)
            out << "*\n";
        for (const std::string& slug : p.consoles)
            out << slug << "\n";
        if (!out.flush())
            return false;
    }
    fs::rename(tmp, where, ec);
    return !ec;
}

}  // namespace

std::string pendingPath(const std::string& root) { return root + "/.pc-backup-pending"; }

Pending readPending(const std::string& file) {
    Pending p;
    std::ifstream in(emu::fromUtf8(file), std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == "*")
            p.all = true;
        else if (validConsole(line) &&
                 std::find(p.consoles.begin(), p.consoles.end(), line) == p.consoles.end())
            p.consoles.push_back(line);
    }
    if (p.all)
        p.consoles.clear();
    return p;
}

bool addPending(const std::string& file, const Pending& more) {
    Pending p = readPending(file);
    p.all = p.all || more.all;
    for (const std::string& slug : more.consoles)
        if (validConsole(slug) && std::find(p.consoles.begin(), p.consoles.end(), slug) == p.consoles.end())
            p.consoles.push_back(slug);
    if (p.all)
        p.consoles.clear();
    return writePending(file, p);
}

bool clearPending(const std::string& file, const Pending& ran) {
    Pending p = readPending(file);
    if (ran.all) {
        p = {};
    } else {
        for (const std::string& slug : ran.consoles)
            p.consoles.erase(std::remove(p.consoles.begin(), p.consoles.end(), slug), p.consoles.end());
    }
    return writePending(file, p);
}

std::string localPath(const std::string& root, const std::string& kind, const std::string& console,
                      const std::string& path) {
    return root + "/" + kind + "/" + console + "/" + path;
}

std::string keptPath(const std::string& root, const std::string& stamp, const std::string& kind,
                     const std::string& console, const std::string& path) {
    return root + "/saves/.before-restore/" + stamp + "/" + kind + "/" + console + "/" + path;
}

// MARK: - With the host

Outcome outcomeOf(const Reply& reply) {
    const long xml = xmlStatus(reply.body);
    if (reply.status == 0)
        return Outcome::Unreachable;
    if (reply.status == 404 || xml == 404)
        return Outcome::NotSupported;
    if (reply.status == 503 || xml == 503)
        return Outcome::Busy;
    if (reply.status < 200 || reply.status >= 300 || (xml != 0 && xml != 200))
        return Outcome::Failed;
    return Outcome::Done;
}

Outcome statusOutcome(const Reply& reply) {
    if (reply.status == 0)
        return Outcome::Unreachable;
    if (reply.status == 404)
        return Outcome::NotSupported;
    if (reply.status == 503)
        return Outcome::Busy;
    if (reply.status < 200 || reply.status >= 300)
        return Outcome::Failed;
    return Outcome::Done;
}

Outcome caps(Link& link, Caps& out) {
    const Reply reply = link.get("files/caps", "");
    const Outcome outcome = outcomeOf(reply);
    if (outcome != Outcome::Done)
        return outcome;
    return parseCaps(reply.body, out) ? Outcome::Done : Outcome::NotSupported;
}

Outcome list(Link& link, const std::string& kind, const std::string& console, std::vector<Entry>& out) {
    const Reply reply = link.get("saves/list", query(kind, console));
    const Outcome outcome = outcomeOf(reply);
    out = outcome == Outcome::Done ? parseList(reply.body) : std::vector<Entry>{};
    return outcome;
}

Outcome versions(Link& link, const std::string& kind, const std::string& console, const std::string& path,
                 std::vector<Version>& out) {
    const Reply reply = link.get("saves/versions", query(kind, console, path));
    const Outcome outcome = outcomeOf(reply);
    out = outcome == Outcome::Done ? parseVersions(reply.body) : std::vector<Version>{};
    return outcome;
}

Outcome upload(Link& link, const std::string& kind, const std::string& console, const std::string& file,
               const Entry& entry, uint64_t chunk, const std::atomic<bool>* cancel, bool* changedOnHost) {
    std::ifstream in(emu::fromUtf8(file), std::ios::binary);
    if (!in)
        return Outcome::Failed;
    chunk = std::max<uint64_t>(1, std::min(chunk, kChunk));
    const std::string where = query(kind, console, entry.path);
    std::string body;
    uint64_t offset = 0;
    int resyncs = 0;
    do {
        if (cancelled(cancel))
            return Outcome::Cancelled;
        body.resize((size_t)std::min(chunk, entry.size - offset));
        in.seekg((std::streamoff)offset);
        in.read(body.data(), (std::streamsize)body.size());
        if ((uint64_t)in.gcount() != body.size())
            return Outcome::Failed;  // shorter than when it was read: next time
        const Reply reply = link.post("saves/put", where + "&offset=" + std::to_string(offset), body);
        if (reply.status == 409 && ++resyncs <= 3) {
            // The host has another amount of this file: go on from there.
            const uint64_t received = parseReceived(reply.body);
            offset = received <= entry.size ? received : 0;
            continue;
        }
        const Outcome outcome = outcomeOf(reply);
        if (outcome != Outcome::Done)
            return outcome;
        offset += body.size();
    } while (offset < entry.size);

    const Reply done = link.post("saves/commit",
                                 where + "&size=" + std::to_string(entry.size) + "&sha256=" + entry.sha256 +
                                     "&mtime=" + std::to_string(entry.mtime),
                                 "");
    const Outcome outcome = outcomeOf(done);
    if (outcome == Outcome::Done && changedOnHost)
        *changedOnHost = parseChanged(done.body);
    return outcome;
}

Result backup(Link& link, const std::string& root, const std::string& console, const std::vector<std::string>& kinds,
              const Caps& caps, const std::atomic<bool>* cancel, const std::function<void(int, int)>& progress) {
    Result result;
    if (!validConsole(console)) {
        result.outcome = Outcome::Failed;
        return result;
    }
    struct Job {
        std::string kind;
        Entry entry;
    };
    std::vector<Job> jobs;
    for (const std::string& kind : kinds) {
        const std::vector<Entry> local =
            scan(root + "/" + kind + "/" + console, std::min(caps.maxFile, kMaxFile), &result.skipped, cancel);
        if (cancelled(cancel)) {
            result.outcome = Outcome::Cancelled;
            return result;
        }
        if (local.empty())
            continue;
        std::vector<Entry> remote;
        const Outcome listed = list(link, kind, console, remote);
        if (listed != Outcome::Done) {
            result.outcome = listed;
            return result;
        }
        const std::vector<Entry> todo = changed(local, remote);
        result.same += (int)(local.size() - todo.size());
        for (const Entry& e : todo)
            jobs.push_back({kind, e});
    }
    int done = 0;
    for (const Job& job : jobs) {
        bool fresh = false;
        const Outcome outcome = upload(link, job.kind, console, localPath(root, job.kind, console, job.entry.path),
                                       job.entry, caps.maxChunk, cancel, &fresh);
        if (outcome == Outcome::Done) {
            result.uploaded += fresh ? 1 : 0;
            result.same += fresh ? 0 : 1;
            result.bytes += job.entry.size;
        } else if (outcome == Outcome::Failed) {
            result.failed++;  // that file only; the others still go
        } else {
            result.outcome = outcome;  // the host went, is busy or this was stopped
            return result;
        }
        if (progress)
            progress(++done, (int)jobs.size());
    }
    if (result.failed > 0)
        result.outcome = Outcome::Failed;
    return result;
}

Outcome restore(Link& link, const std::string& root, const std::string& kind, const std::string& console,
                const std::string& path, const std::string& version, const std::string& sha256,
                const std::string& stamp, const std::atomic<bool>* cancel) {
    if (!validConsole(console) || !validPath(path) || (kind != kSaves && kind != kStates))
        return Outcome::Failed;
    const fs::path target = emu::fromUtf8(localPath(root, kind, console, path));
    fs::path part = target;
    part += ".restore.part";
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);

    std::string where = query(kind, console, path);
    if (!version.empty())
        where += "&version=" + encode(version);
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out)
            return Outcome::Failed;
        uint64_t offset = 0, total = 0;
        do {
            if (cancelled(cancel)) {
                out.close();
                fs::remove(part, ec);
                return Outcome::Cancelled;
            }
            const Reply reply = link.get("saves/get", where + "&offset=" + std::to_string(offset));
            // The body is the file itself: only the HTTP status tells an error.
            Outcome outcome = statusOutcome(reply);
            if (outcome == Outcome::Done && reply.body.empty() && offset < reply.total)
                outcome = Outcome::Failed;  // nothing more, yet short
            if (outcome != Outcome::Done) {
                out.close();
                fs::remove(part, ec);
                return outcome;
            }
            total = reply.total;
            out.write(reply.body.data(), (std::streamsize)reply.body.size());
            offset += reply.body.size();
        } while (offset < total);
        if (!out.flush() || offset != total) {
            out.close();
            fs::remove(part, ec);
            return Outcome::Failed;
        }
    }
    if (!sha256.empty() && sha256File(emu::toUtf8(part), cancel) != sha256) {
        fs::remove(part, ec);
        return cancelled(cancel) ? Outcome::Cancelled : Outcome::Failed;
    }

    // What is here is kept first; only then does it go.
    const bool had = fs::exists(target, ec);
    const fs::path kept = emu::fromUtf8(keptPath(root, stamp, kind, console, path));
    if (had) {
        fs::create_directories(kept.parent_path(), ec);
        fs::copy_file(target, kept, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            fs::remove(part, ec);
            return Outcome::Failed;
        }
        fs::remove(target, ec);
    }
    fs::rename(part, target, ec);
    if (ec) {
        std::error_code back;
        if (had)
            fs::copy_file(kept, target, fs::copy_options::overwrite_existing, back);
        fs::remove(part, back);
        return Outcome::Failed;
    }
    return Outcome::Done;
}

}  // namespace pcsaves
