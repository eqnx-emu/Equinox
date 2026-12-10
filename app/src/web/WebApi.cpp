//
//  WebApi.cpp
//  Equinox
//

#include "WebApi.hpp"
#include "WebText.hpp"

#include "LibraryCatalog.hpp"
#include "LibraryFiles.hpp"
#include "LibraryUrl.hpp"
#include "Multipart.hpp"
#include "emu/PathUtf8.hpp"

#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>

namespace fs = std::filesystem;

namespace web {

namespace {

using Json = std::unique_ptr<json_t, decltype(&json_decref)>;

Json parse(const std::string& text) { return Json(json_loads(text.c_str(), 0, nullptr), json_decref); }

bool confirmed(const HttpRequest& request) {
    Json body = parse(request.body);
    return body && json_is_true(json_object_get(body.get(), "confirm"));
}

std::vector<std::string> split(const std::string& path) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (at < path.size()) {
        const size_t end = std::min(path.find('/', at), path.size());
        if (end > at)
            parts.push_back(path.substr(at, end - at));
        at = end + 1;
    }
    return parts;
}

bool safeId(const std::string& id) {
    return !id.empty() && id.size() <= 40 &&
           std::all_of(id.begin(), id.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '-'; });
}

const char* typeOf(const std::string& name) {
    const auto ends = [&name](const char* tail) {
        const std::string t = tail;
        return name.size() >= t.size() && name.compare(name.size() - t.size(), t.size(), t) == 0;
    };
    if (ends(".html"))
        return "text/html; charset=utf-8";
    if (ends(".js"))
        return "text/javascript; charset=utf-8";
    if (ends(".css"))
        return "text/css; charset=utf-8";
    if (ends(".svg"))
        return "image/svg+xml";
    if (ends(".ttf"))
        return "font/ttf";
    return "application/octet-stream";
}

// The files of the page, and nothing else: the fonts are the console's own.
bool pageFile(const std::string& path) {
    static const char* const files[] = {"/",
                                        "/index.html",
                                        "/app.js",
                                        "/style.css",
                                        "/icon.svg",
                                        "/fonts/big_shoulders_900.ttf",
                                        "/fonts/hanken_grotesk_600.ttf",
                                        "/fonts/hanken_grotesk_700.ttf"};
    return std::any_of(std::begin(files), std::end(files), [&path](const char* f) { return path == f; });
}

uint64_t nowMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

std::string jsonString(const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char hex[8];
                std::snprintf(hex, sizeof hex, "\\u%04x", c);
                out += hex;
            } else {
                out += (char)c;
            }
        }
    }
    return out + "\"";
}

bool parseTitleId(const std::string& text, uint64_t& id) {
    if (text.size() != 16 || !std::all_of(text.begin(), text.end(), [](char c) { return std::isxdigit((unsigned char)c); }))
        return false;
    id = std::stoull(text, nullptr, 16);
    return true;
}

std::string titleIdText(uint64_t id) {
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llX", (unsigned long long)id);
    return hex;
}

bool WebApi::uploadName(const std::string& name) {
    if (name.empty() || name.size() > 200 || name[0] == '.')
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|')
            return false;
    std::string tail = name.size() >= 4 ? name.substr(name.size() - 4) : "";
    for (char& c : tail)
        c = (char)std::tolower((unsigned char)c);
    return tail == ".nsp" || tail == ".nsz";
}

WebApi::WebApi(Backend& backend, WebAuth& auth) : backend_(backend), auth_(auth) {}

WebApi::~WebApi() = default;

std::string WebApi::folderOf(const std::string& id) const { return backend_.uploadFolder() + "/" + id; }

std::optional<HttpReply> WebApi::gate(const HttpRequest& request, bool& authorized) {
    authorized = false;
    const std::string host = request.header("host");
    if (!allowedHost(host))
        return HttpReply::error(403, "host");
    // Only our page sends it; another site's page cannot without asking first.
    if (request.method != "GET" && request.method != "HEAD") {
        if (request.header("x-eqnx") != "1")
            return HttpReply::error(403, "csrf");
        const std::string origin = request.header("origin");
        if (!origin.empty() && origin != "http://" + host)
            return HttpReply::error(403, "origin");
    }
    authorized = auth_.check(WebAuth::tokenOf(request.header("cookie")));
    return std::nullopt;
}

HttpReply WebApi::handle(const HttpRequest& request) {
    // Every text of the console that reaches the page, errors included: its
    // button glyphs are in no font the browser has.
    HttpReply reply;
    try {
        reply = serve(request);
    } catch (const Busy&) {
        throw;
    } catch (const std::exception& e) {
        throw std::runtime_error(readableKeys(e.what()));  // the server answers 500 with it
    }
    if (reply.type == "application/json")
        reply.body = readableKeys(reply.body);
    return reply;
}

HttpReply WebApi::serve(const HttpRequest& request) {
    bool authorized = false;
    if (auto refused = gate(request, authorized))
        return *refused;
    const std::string& p = request.path;
    if (request.method == "GET" && pageFile(p)) {
        const std::string name = p == "/" ? "index.html" : p.substr(1);
        std::string body = backend_.asset(name);
        if (body.empty())
            return HttpReply::error(404, "not_found");
        HttpReply reply = HttpReply::json(200, std::move(body));
        reply.type = typeOf(name);
        if (name.rfind("fonts/", 0) == 0)
            reply.headers.push_back({"Cache-Control", "max-age=604800"});
        reply.headers.push_back({"Content-Security-Policy",
                                 "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; "
                                 "frame-ancestors 'none'"});
        reply.headers.push_back({"X-Frame-Options", "DENY"});
        return reply;
    }
    if (p == "/api/strings" && request.method == "GET")
        return HttpReply::json(200, backend_.strings());
    if (p == "/api/hello" && request.method == "GET")
        return HttpReply::json(200, "{\"paired\":" + std::string(authorized ? "true" : "false") +
                                        ",\"about\":" + backend_.about() + "}");
    if (p == "/api/login" && request.method == "POST")
        return login(request);
    if (p.rfind("/api/", 0) != 0)
        return HttpReply::error(404, "not_found");
    if (!authorized)
        return HttpReply::error(401, "login");
    return route(request);
}

HttpReply WebApi::login(const HttpRequest& request) {
    Json body = parse(request.body);
    const json_t* pin = body ? json_object_get(body.get(), "pin") : nullptr;
    if (!json_is_string(pin))
        return HttpReply::error(400, "pin");
    std::string token;
    int64_t waitMs = 0;
    switch (auth_.login(json_string_value(pin), token, waitMs)) {
    case WebAuth::Login::Ok: {
        HttpReply reply = HttpReply::json(200, "{\"ok\":true}");
        reply.headers.push_back({"Set-Cookie", std::string(WebAuth::kCookie) + "=" + token +
                                                   "; Path=/; HttpOnly; SameSite=Strict; Max-Age=43200"});
        backend_.did("login");
        return reply;
    }
    case WebAuth::Login::Wrong:
        return HttpReply::json(401, "{\"error\":\"wrong_pin\",\"wait\":" + std::to_string((waitMs + 999) / 1000) + "}");
    case WebAuth::Login::Locked:
    default:
        return HttpReply::json(429, "{\"error\":\"locked\",\"wait\":" + std::to_string((waitMs + 999) / 1000) + "}");
    }
}

HttpReply WebApi::route(const HttpRequest& request) {
    const std::vector<std::string> parts = split(request.path);  // "api", ...
    const std::string& m = request.method;
    const size_t n = parts.size();
    const auto at = [&parts](size_t i) -> const std::string& {
        static const std::string none;
        return i < parts.size() ? parts[i] : none;
    };

    if (n == 2 && at(1) == "logout" && m == "POST") {
        auth_.logout(WebAuth::tokenOf(request.header("cookie")));
        HttpReply reply = HttpReply::json(200, "{\"ok\":true}");
        reply.headers.push_back(
            {"Set-Cookie", std::string(WebAuth::kCookie) + "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0"});
        return reply;
    }
    if (n == 2 && at(1) == "settings") {
        if (m == "GET")
            return HttpReply::json(200, backend_.settings());
        if (m != "PUT")
            return HttpReply::error(405, "method");
        Json body = parse(request.body);
        json_t* values = body ? json_object_get(body.get(), "values") : nullptr;
        if (!json_is_object(values))
            return HttpReply::error(400, "values");
        if (!json_is_true(json_object_get(body.get(), "confirm")))
            return HttpReply::error(409, "confirm");
        char* text = json_dumps(values, JSON_COMPACT);
        const std::string changes = text ? text : "{}";
        std::free(text);
        std::string result, error;
        if (!backend_.applySettings(changes, result, error))
            return HttpReply::json(422, "{\"error\":\"invalid\",\"field\":" + jsonString(error) + "}");
        backend_.did("settings");
        return HttpReply::json(200, result);
    }
    if (n == 2 && at(1) == "library")
        return library(request);
    if (n == 3 && at(1) == "library" && at(2) == "files")
        return libraryFiles(request);
    if (n == 2 && at(1) == "games" && m == "GET") {
        std::string games = backend_.games();
        return games.empty() ? HttpReply::error(503, "console") : HttpReply::json(200, games);
    }
    uint64_t id = 0;
    if (n >= 3 && at(1) == "games" && parseTitleId(at(2), id)) {
        if (n == 3 && m == "DELETE") {
            if (!confirmed(request))
                return HttpReply::error(409, "confirm");
            std::string error;
            if (!backend_.remove(id, 0, error))
                return HttpReply::json(500, "{\"error\":" + jsonString(error) + "}");
            backend_.did("remove");
            return HttpReply::json(200, "{\"ok\":true}");
        }
        if (n == 4 && at(3) == "icon" && m == "GET") {
            std::string jpeg = backend_.icon(id);
            if (jpeg.empty())
                return HttpReply::error(404, "icon");
            HttpReply reply = HttpReply::json(200, std::move(jpeg));
            reply.type = "image/jpeg";
            reply.headers.push_back({"Cache-Control", "private, max-age=86400"});
            return reply;
        }
        if (n == 4 && at(3) == "contents" && m == "GET")
            return HttpReply::json(200, backend_.contents(id));
        uint64_t content = 0;
        if (n == 5 && at(3) == "contents" && m == "DELETE" && parseTitleId(at(4), content) && content != id) {
            if (!confirmed(request))
                return HttpReply::error(409, "confirm");
            std::string error;
            if (!backend_.remove(id, content, error))
                return HttpReply::json(500, "{\"error\":" + jsonString(error) + "}");
            backend_.did("remove_content");
            return HttpReply::json(200, "{\"ok\":true}");
        }
        if (n == 4 && at(3) == "saves" && m == "GET")
            return HttpReply::json(200, "{\"count\":" + std::to_string(backend_.saveCount(id)) + "}");
        if (n == 4 && at(3) == "save.zip" && m == "GET") {
            std::string name, error;
            auto stream = backend_.saves(id, name, error);
            if (!stream)
                return HttpReply::json(404, "{\"error\":" + jsonString(error) + "}");
            HttpReply reply;
            reply.type = "application/zip";
            reply.stream = std::move(stream);
            reply.headers.push_back({"Content-Disposition", "attachment; filename=\"" + name + "\""});
            backend_.did("backup");
            return reply;
        }
        return HttpReply::error(404, "not_found");
    }
    if (n == 2 && at(1) == "saves" && m == "GET")
        return HttpReply::json(200, "{\"count\":" + std::to_string(backend_.saveCount(std::nullopt)) + "}");
    if (n == 2 && at(1) == "saves.zip" && m == "GET") {
        std::string name, error;
        auto stream = backend_.saves(std::nullopt, name, error);
        if (!stream)
            return HttpReply::json(404, "{\"error\":" + jsonString(error) + "}");
        HttpReply reply;
        reply.type = "application/zip";
        reply.stream = std::move(stream);
        reply.headers.push_back({"Content-Disposition", "attachment; filename=\"" + name + "\""});
        backend_.did("backup_all");
        return reply;
    }
    if (n == 2 && at(1) == "space" && m == "GET") {
        std::string out = "{";
        for (const char* where : {"temp", "sd", "nand"}) {
            uint64_t bytes = 0;
            out += std::string(out.size() > 1 ? "," : "") + "\"" + where + "\":" +
                   (backend_.freeSpace(where, bytes) ? std::to_string(bytes) : "null");
        }
        return HttpReply::json(200, out + "}");
    }
    if (n == 2 && at(1) == "installs" && m == "GET")
        return HttpReply::json(200, backend_.installs());
    if (n == 2 && at(1) == "uploads") {
        if (m == "GET")
            return uploads();
        if (m == "POST")
            return begin(request);
        return HttpReply::error(405, "method");
    }
    if (n == 3 && at(1) == "uploads" && m == "DELETE" && safeId(at(2)))
        return cancel(at(2));
    if (n == 4 && at(1) == "uploads" && at(3) == "install" && m == "POST" && safeId(at(2)))
        return submit(at(2), request);
    return HttpReply::error(404, "not_found");
}

// MARK: - My library

// GET: {"url":…, "stats_url":…, "max":…, "hide_few":…, "hide_few_max":…}.
// PUT {"values":{"url":…, "stats_url":…, "hide_few":…}, "confirm":true}: any
// of them. An address as typed, empty forgets it, checked as the console's
// keyboard checks it; the limit a whole number from 0 (off) to hide_few_max.
// Nothing is saved when one is refused.
HttpReply WebApi::library(const HttpRequest& request) {
    const auto current = [this]() {
        Backend::Library now;
        if (!backend_.library(now))
            return HttpReply::error(503, "console");
        return HttpReply::json(200, "{\"url\":" + jsonString(now.url) + ",\"stats_url\":" + jsonString(now.statsUrl) +
                                        ",\"max\":" + std::to_string(library::kMaxUrl) +
                                        ",\"hide_few\":" + std::to_string(now.hideFew) +
                                        ",\"hide_few_max\":" + std::to_string(library::kMaxHideFew) + "}");
    };
    if (request.method == "GET")
        return current();
    if (request.method != "PUT")
        return HttpReply::error(405, "method");
    Json body = parse(request.body);
    json_t* values = body ? json_object_get(body.get(), "values") : nullptr;
    if (!json_is_object(values) || json_object_size(values) == 0)
        return HttpReply::error(400, "values");
    if (!json_is_true(json_object_get(body.get(), "confirm")))
        return HttpReply::error(409, "confirm");
    Backend::LibraryChange change;
    const char* key;
    json_t* value;
    json_object_foreach(values, key, value) {
        const std::string name = key;
        const auto refused = [&name] {
            return HttpReply::json(422, "{\"error\":\"invalid\",\"field\":" + jsonString(name) + "}");
        };
        if (name == "hide_few") {
            if (!json_is_integer(value) || json_integer_value(value) < 0 ||
                json_integer_value(value) > library::kMaxHideFew)
                return refused();
            change.hideFew = static_cast<int>(json_integer_value(value));
            continue;
        }
        std::optional<std::string>* into = name == "url"         ? &change.url
                                           : name == "stats_url" ? &change.statsUrl
                                                                 : nullptr;
        std::string typed;
        // Read to its length: a NUL inside would be refused, not cut there.
        if (!into || !json_is_string(value) ||
            !library::typedUrl(std::string(json_string_value(value), json_string_length(value)), typed))
            return refused();
        *into = typed;
    }
    std::string error;
    if (!backend_.setLibrary(change, error))
        return error == "busy" ? HttpReply::error(503, "console")
                               : HttpReply::json(500, "{\"error\":" + jsonString(error) + "}");
    backend_.did("library");
    return current();
}

// MARK: - File sources

// GET: {"sources":[{"id":…, "address":…}], "max":…}: the addresses without their
// user and password. POST {"add":"<address>", "confirm":true} or
// {"remove":"<id>", "confirm":true}: an address checked as the console's keyboard
// checks it (library::typedUrl); an id as the GET named it. Answers with the list.
// Nothing is saved when one is refused.
HttpReply WebApi::libraryFiles(const HttpRequest& request) {
    const auto current = [this]() {
        std::vector<Backend::FileSource> now;
        if (!backend_.fileSources(now))
            return HttpReply::error(503, "console");
        std::string out = "{\"sources\":[";
        for (size_t i = 0; i < now.size(); i++)
            out += std::string(i ? "," : "") + "{\"id\":" + jsonString(now[i].id) +
                   ",\"address\":" + jsonString(library::files::redact(now[i].address)) + "}";
        return HttpReply::json(200, out + "],\"max\":" + std::to_string(library::files::kMaxSourceUrls) + "}");
    };
    const auto failed = [](const std::string& error) {
        if (error == "busy")
            return HttpReply::error(503, "console");
        if (error == "not_found")
            return HttpReply::error(404, "not_found");
        if (error == "limit" || error == "duplicate")
            return HttpReply::json(422, "{\"error\":" + jsonString(error) + "}");
        return HttpReply::json(500, "{\"error\":" + jsonString(error) + "}");
    };
    const auto sourceId = [](const std::string& id) {
        return !id.empty() && id.size() <= 32 &&
               std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
    };
    if (request.method == "GET")
        return current();
    if (request.method != "POST")
        return HttpReply::error(405, "method");
    Json body = parse(request.body);
    const json_t* add = body ? json_object_get(body.get(), "add") : nullptr;
    const json_t* remove = body ? json_object_get(body.get(), "remove") : nullptr;
    if ((add == nullptr) == (remove == nullptr))
        return HttpReply::error(400, "values");
    if (!json_is_true(json_object_get(body.get(), "confirm")))
        return HttpReply::error(409, "confirm");
    std::string error;
    if (add) {
        std::string typed;
        if (!json_is_string(add) ||
            !library::typedUrl(std::string(json_string_value(add), json_string_length(add)), typed))
            return HttpReply::json(422, "{\"error\":\"invalid\",\"field\":\"add\"}");
        if (!backend_.addFileSource(typed, error))
            return failed(error);
    } else {
        const std::string id = json_is_string(remove) ? json_string_value(remove) : "";
        if (!json_is_string(remove) || !sourceId(id))
            return HttpReply::error(400, "id");
        if (!backend_.removeFileSource(id, error))
            return failed(error);
    }
    backend_.did("library");
    return current();
}

// MARK: - Uploads

HttpReply WebApi::begin(const HttpRequest& request) {
    Json body = parse(request.body);
    json_t* files = body ? json_object_get(body.get(), "files") : nullptr;
    const json_t* target = body ? json_object_get(body.get(), "target") : nullptr;
    if (!json_is_array(files) || json_array_size(files) == 0 || json_array_size(files) > kMaxFilesInBatch)
        return HttpReply::error(400, "files");
    const std::string where = json_is_string(target) ? json_string_value(target) : "";
    if (where != "sd" && where != "nand")
        return HttpReply::error(400, "target");
    Batch batch;
    batch.target = where;
    uint64_t total = 0;
    size_t i;
    json_t* file;
    json_array_foreach(files, i, file) {
        const json_t* name = json_object_get(file, "name");
        const json_t* size = json_object_get(file, "size");
        if (!json_is_string(name) || !json_is_integer(size) || json_integer_value(size) <= 0)
            return HttpReply::error(400, "files");
        const std::string text = json_string_value(name);
        if (!uploadName(text))
            return HttpReply::json(400, "{\"error\":\"name\",\"name\":" + jsonString(text) + "}");
        for (const auto& [other, bytes] : batch.files)
            if (other == text)
                return HttpReply::json(400, "{\"error\":\"twice\",\"name\":" + jsonString(text) + "}");
        const uint64_t bytes = (uint64_t)json_integer_value(size);
        total += bytes;
        if (total > kMaxUpload)
            return HttpReply::error(413, "too_large");
        batch.files.push_back({text, bytes});
    }
    // The files wait on the card, then install: on the card too, or in the
    // console's memory. An NSZ grows when it installs; the installer checks again.
    uint64_t temp = 0, install = 0;
    const bool knowTemp = backend_.freeSpace("temp", temp);
    const uint64_t needTemp = total + kSpaceMargin + (where == "sd" ? total : 0);
    if (knowTemp && temp < needTemp)
        return HttpReply::json(507, "{\"error\":\"no_space\",\"where\":\"temp\",\"need\":" + std::to_string(needTemp) +
                                        ",\"free\":" + std::to_string(temp) + "}");
    if (where == "nand" && backend_.freeSpace("nand", install) && install < total + 512ull * 1024 * 1024)
        return HttpReply::json(507, "{\"error\":\"no_space\",\"where\":\"nand\",\"need\":" +
                                        std::to_string(total + 512ull * 1024 * 1024) +
                                        ",\"free\":" + std::to_string(install) + "}");
    std::lock_guard<std::mutex> lock(mutex_);
    batch.id = "web-" + std::to_string(nowMs() % 100000000) + "-" + std::to_string(nextBatch_++);
    // Named after the base game when a name shows it ("Game [0100…000].nsp"),
    // else after the first file.
    std::string named = batch.files.front().first;
    const auto base = [](const std::string& file) {
        for (size_t at = file.find('['); at != std::string::npos; at = file.find('[', at + 1)) {
            uint64_t id;
            if (file.size() >= at + 18 && file[at + 17] == ']' && parseTitleId(file.substr(at + 1, 16), id))
                return (id & 0xFFF) == 0;
        }
        return false;
    };
    for (const auto& [file, bytes] : batch.files)
        if (base(file)) {
            named = file;
            break;
        }
    batch.name = named.substr(0, named.size() - 4);
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(folderOf(batch.id)), ec);
    if (ec)
        return HttpReply::error(500, "folder");
    const std::string id = batch.id;
    batches_[id] = std::move(batch);
    return HttpReply::json(200, "{\"id\":" + jsonString(id) + "}");
}

// Paths are UTF-8; Windows opens them as UTF-16.
static FILE* openWrite(const std::string& path) {
#ifdef _WIN32
    return _wfopen(emu::fromUtf8(path).c_str(), L"wb");
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

class UploadSink : public BodySink {
  public:
    UploadSink(WebApi& api, std::string id, std::string folder, const std::string& boundary)
        : api_(api), id_(std::move(id)), folder_(std::move(folder)), parts_(boundary) {
        parts_.onBegin = [this](const Multipart::Part& part) { return open(part); };
        parts_.onData = [this](const char* data, size_t size) { return store(data, size); };
        parts_.onEnd = [this] { return close(); };
    }
    ~UploadSink() override { abort(); }

    bool write(const char* data, size_t size) override { return parts_.feed(data, size); }

    HttpReply finish() override {
        if (!parts_.done()) {
            abort();
            return HttpReply::error(400, "incomplete");
        }
        std::string names;
        for (const std::string& name : done_)
            names += (names.empty() ? "" : ",") + jsonString(name);
        return HttpReply::json(200, "{\"received\":[" + names + "]}");
    }

    void abort() override {
        std::error_code ec;
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
            fs::remove_all(emu::fromUtf8(partPath()), ec);
        }
        // Cancelled while this wrote: the folder could not go with a file open.
        if (!setReceiving("", 0))
            fs::remove_all(emu::fromUtf8(folder_), ec);
    }

    HttpReply refusal() override {
        return HttpReply::json(why_ == "no_space" ? 507 : 400, "{\"error\":" + jsonString(why_.empty() ? parts_.error() : why_) + "}");
    }

  private:
    std::string partPath() const { return folder_ + "/" + name_ + ".part"; }

    // False: the batch is gone (cancelled).
    bool setReceiving(const std::string& name, uint64_t bytes) {
        std::lock_guard<std::mutex> lock(api_.mutex_);
        auto it = api_.batches_.find(id_);
        if (it == api_.batches_.end())
            return false;
        it->second.receiving = name;
        it->second.receivingBytes = bytes;
        return true;
    }

    // The next piece of a split file: "00", "01"...
    bool nextPiece() {
        if (file_)
            std::fclose(file_);
        char piece[16];
        std::snprintf(piece, sizeof piece, "%02u", pieces_++);
        file_ = openWrite(partPath() + "/" + piece);
        inPiece_ = 0;
        return file_ != nullptr;
    }

    bool open(const Multipart::Part& part) {
        // Old browsers send the whole path.
        std::string name = part.filename;
        const size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos)
            name = name.substr(slash + 1);
        {
            std::lock_guard<std::mutex> lock(api_.mutex_);
            auto it = api_.batches_.find(id_);
            if (it == api_.batches_.end() || it->second.submitted)
                return refuse("batch");
            const auto& files = it->second.files;
            const auto found = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.first == name; });
            if (found == files.end())
                return refuse("not_announced");
            if (it->second.received.count(name) || it->second.receiving == name)
                return refuse("twice");
            expected_ = found->second;
        }
        name_ = name;
        written_ = 0;
        split_ = expected_ > api_.partSize;
        pieces_ = 0;
        std::error_code ec;
        if (split_) {
            fs::create_directories(emu::fromUtf8(partPath()), ec);
            if (ec || !nextPiece())
                return refuse("write");
        } else {
            file_ = openWrite(partPath());
            if (!file_)
                return refuse("write");
        }
        if (!setReceiving(name_, 0))
            return refuse("cancelled");
        return true;
    }

    bool store(const char* data, size_t size) {
        if (!file_)
            return refuse("no_file");
        if (written_ + size > expected_)
            return refuse("size");
        while (size > 0) {
            if (split_ && inPiece_ == api_.partSize && !nextPiece())
                return refuse("write");
            const size_t take = split_ ? (size_t)std::min<uint64_t>(size, api_.partSize - inPiece_) : size;
            if (std::fwrite(data, 1, take, file_) != take)
                return refuse("no_space");
            written_ += take;
            inPiece_ += take;
            data += take;
            size -= take;
            // Each megabyte: the page sees it, and a cancel stops it.
            if ((written_ & ~0xFFFFFull) != ((written_ - take) & ~0xFFFFFull) || written_ == expected_)
                if (!setReceiving(name_, written_))
                    return refuse("cancelled");
        }
        return true;
    }

    bool close() {
        if (!file_)
            return refuse("no_file");
        const bool flushed = std::fflush(file_) == 0;
        std::fclose(file_);
        file_ = nullptr;
        std::error_code ec;
        if (!flushed || written_ != expected_) {
            fs::remove_all(emu::fromUtf8(partPath()), ec);
            return refuse(flushed ? "size" : "no_space");
        }
        fs::rename(emu::fromUtf8(partPath()), emu::fromUtf8(folder_ + "/" + name_), ec);
        if (ec) {
            fs::remove_all(emu::fromUtf8(partPath()), ec);
            return refuse("write");
        }
        {
            std::lock_guard<std::mutex> lock(api_.mutex_);
            auto it = api_.batches_.find(id_);
            if (it == api_.batches_.end())
                return refuse("cancelled");  // abort() drops the folder
            it->second.received[name_] = written_;
            it->second.receiving.clear();
            it->second.receivingBytes = 0;
        }
        done_.push_back(name_);
        return true;
    }

    bool refuse(const std::string& why) {
        if (why_.empty())
            why_ = why;
        return false;
    }

    WebApi& api_;
    std::string id_, folder_;
    Multipart parts_;
    FILE* file_ = nullptr;
    std::string name_, why_;
    uint64_t written_ = 0, expected_ = 0, inPiece_ = 0;
    bool split_ = false;
    unsigned pieces_ = 0;
    std::vector<std::string> done_;
};

std::unique_ptr<BodySink> WebApi::sink(const HttpRequest& request, HttpReply& refused) {
    const std::vector<std::string> parts = split(request.path);
    if (!(parts.size() == 4 && parts[0] == "api" && parts[1] == "uploads" && parts[3] == "files" &&
          request.method == "POST"))
        return nullptr;
    bool authorized = false;
    if (auto stop = gate(request, authorized)) {
        refused = *stop;
        return nullptr;
    }
    if (!authorized) {
        refused = HttpReply::error(401, "login");
        return nullptr;
    }
    const std::string& id = parts[2];
    const std::string boundary = Multipart::boundaryOf(request.header("content-type"));
    if (!safeId(id) || boundary.empty()) {
        refused = HttpReply::error(400, "multipart");
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = batches_.find(id);
        if (it == batches_.end() || it->second.submitted) {
            refused = HttpReply::error(404, "batch");
            return nullptr;
        }
        uint64_t announced = 0;
        for (const auto& f : it->second.files)
            announced += f.second;
        // The files plus what multipart wraps them in.
        if (request.length > announced + 64 * 1024) {
            refused = HttpReply::error(413, "too_large");
            return nullptr;
        }
    }
    return std::make_unique<UploadSink>(*this, id, folderOf(id), boundary);
}

HttpReply WebApi::submit(const std::string& id, const HttpRequest& request) {
    (void)request;
    std::vector<std::string> paths;
    std::string name, target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = batches_.find(id);
        if (it == batches_.end())
            return HttpReply::error(404, "batch");
        Batch& batch = it->second;
        if (batch.submitted)
            return HttpReply::error(409, "submitted");
        for (const auto& [file, bytes] : batch.files) {
            if (!batch.received.count(file))
                return HttpReply::json(409, "{\"error\":\"missing\",\"name\":" + jsonString(file) + "}");
            paths.push_back(folderOf(id) + "/" + file);
        }
        name = batch.name;
        target = batch.target;
        batch.submitted = true;
    }
    std::string error;
    if (!backend_.install(id, name, paths, target, error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = batches_.find(id);
        if (it != batches_.end())
            it->second.submitted = false;
        return HttpReply::json(500, "{\"error\":" + jsonString(error) + "}");
    }
    backend_.did("install");
    return HttpReply::json(200, "{\"ok\":true}");
}

HttpReply WebApi::cancel(const std::string& id) {
    bool submitted = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = batches_.find(id);
        if (it == batches_.end())
            return HttpReply::error(404, "batch");
        submitted = it->second.submitted;
        batches_.erase(it);
    }
    if (submitted)
        backend_.cancelInstall(id);  // the app deletes the folder once the installer lets go
    else {
        std::error_code ec;
        fs::remove_all(emu::fromUtf8(folderOf(id)), ec);
    }
    return HttpReply::json(200, "{\"ok\":true}");
}

HttpReply WebApi::uploads() {
    std::string out = "{\"batches\":[";
    bool first = true;
    for (const Batch& b : batches()) {
        out += first ? "" : ",";
        first = false;
        out += "{\"id\":" + jsonString(b.id) + ",\"name\":" + jsonString(b.name) + ",\"target\":" +
               jsonString(b.target) + ",\"submitted\":" + (b.submitted ? "true" : "false") + ",\"files\":[";
        for (size_t i = 0; i < b.files.size(); i++) {
            const auto& [name, size] = b.files[i];
            const auto got = b.received.find(name);
            const uint64_t have = got != b.received.end() ? got->second : b.receiving == name ? b.receivingBytes : 0;
            out += (i ? "," : "") + std::string("{\"name\":") + jsonString(name) + ",\"size\":" +
                   std::to_string(size) + ",\"received\":" + std::to_string(have) + "}";
        }
        out += "]}";
    }
    return HttpReply::json(200, out + "],\"installs\":" + backend_.installs() + "}");
}

std::vector<WebApi::Batch> WebApi::batches() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Batch> all;
    for (const auto& [id, batch] : batches_)
        all.push_back(batch);
    return all;
}

void WebApi::forget(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = batches_.find(id);
    if (it != batches_.end() && it->second.submitted)
        batches_.erase(it);
}

void WebApi::dropUnsubmitted() {
    std::vector<std::string> drop;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = batches_.begin(); it != batches_.end();) {
            if (!it->second.submitted) {
                drop.push_back(it->first);
                it = batches_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const std::string& id : drop) {
        std::error_code ec;
        fs::remove_all(emu::fromUtf8(folderOf(id)), ec);
    }
}

}  // namespace web
