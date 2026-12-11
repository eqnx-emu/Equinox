//
//  LibraryFiles.cpp
//  Equinox
//

#include "LibraryFiles.hpp"

#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <unordered_set>

namespace library::files {

namespace {

bool isHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool httpUrl(const std::string& url) {
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

// The "://" of an address, or npos.
size_t schemeEnd(const std::string& url) {
    const size_t at = url.find("://");
    return at == std::string::npos ? std::string::npos : at + 3;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    return (c | 0x20) - 'a' + 10;
}

// Two hex digits to a byte; -1 when they are not.
int hexPair(char a, char b) {
    if (!isHex(a) || !isHex(b))
        return -1;
    return hexValue(a) * 16 + hexValue(b);
}

std::string percentDecode(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const int byte = hexPair(text[i + 1], text[i + 2]);
            if (byte >= 0) {
                out.push_back((char)byte);
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

bool hasControl(const std::string& text) {
    for (unsigned char c : text)
        if (c < 0x20 || c == 0x7f)
            return true;
    return false;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return text;
}

}  // namespace

Kind kindOf(uint64_t titleId) {
    const uint64_t low = titleId & 0xFFF;
    if (low == 0)
        return Kind::Base;
    if (low == 0x800)
        return Kind::Update;
    if (low < 0x800)
        return Kind::Dlc;
    return Kind::Unknown;
}

uint64_t baseOf(uint64_t titleId) {
    switch (kindOf(titleId)) {
    case Kind::Base:
        return titleId;
    case Kind::Update:
        return titleId & ~0xFFFull;
    case Kind::Dlc:
        return (titleId & ~0xFFFull) ^ 0x1000ull;
    case Kind::Unknown:
        break;
    }
    return 0;
}

bool parseTitleId(const std::string& text, uint64_t& out) {
    if (text.size() != 16)
        return false;
    uint64_t value = 0;
    for (char c : text) {
        if (!isHex(c))
            return false;
        value = value * 16 + (uint64_t)hexValue(c);
    }
    out = value;
    return true;
}

std::string fileNameOf(const std::string& url) {
    std::string path = url.substr(0, url.find_first_of("?#"));
    const size_t slash = path.find_last_of('/');
    return percentDecode(slash == std::string::npos ? path : path.substr(slash + 1));
}

bool parseName(const std::string& name, NameInfo& out) {
    const std::string ext = lower(name.size() >= 4 ? name.substr(name.size() - 4) : std::string());
    if (ext != ".nsp" && ext != ".nsz")
        return false;
    NameInfo info;
    info.nsz = ext == ".nsz";
    for (size_t open = name.find('['); open != std::string::npos; open = name.find('[', open + 1)) {
        const size_t close = name.find(']', open + 1);
        if (close == std::string::npos)
            break;
        const std::string tag = name.substr(open + 1, close - open - 1);
        uint64_t id = 0;
        if (info.titleId == 0 && parseTitleId(tag, id)) {
            info.titleId = id;
        } else if (tag.size() >= 2 && tag.size() <= 11 && (tag[0] == 'v' || tag[0] == 'V') &&
                   std::all_of(tag.begin() + 1, tag.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            uint64_t number = 0;
            for (size_t d = 1; d < tag.size(); ++d)
                number = number * 10 + (uint64_t)(tag[d] - '0');
            if (info.version == 0 && number <= UINT32_MAX)
                info.version = (uint32_t)number;
        }
    }
    if (info.titleId == 0)
        return false;
    out = info;
    return true;
}

bool resolveUrl(const std::string& indexUrl, const std::string& ref, std::string& out) {
    std::string url;
    // A reference with any other scheme (ftp://, file://) is refused, not
    // read as a relative path.
    if (ref.find("://") != std::string::npos && !httpUrl(ref))
        return false;
    if (httpUrl(ref)) {
        url = ref;
    } else if (!ref.empty() && ref[0] == '/') {
        const size_t start = schemeEnd(indexUrl);
        if (start == std::string::npos)
            return false;
        const size_t host = indexUrl.find('/', start);
        url = indexUrl.substr(0, host == std::string::npos ? indexUrl.size() : host) + ref;
    } else {
        const size_t start = schemeEnd(indexUrl);
        if (start == std::string::npos)
            return false;
        const std::string path = indexUrl.substr(0, indexUrl.find_first_of("?#"));
        const size_t slash = path.find_last_of('/');
        if (slash == std::string::npos || slash < start)
            return false;
        url = path.substr(0, slash + 1) + ref;
    }
    std::string spaced;
    for (char c : url) {
        if (c == ' ')
            spaced += "%20";
        else
            spaced.push_back(c);
    }
    if (!httpUrl(spaced) || spaced.size() > kMaxUrlBytes || hasControl(spaced))
        return false;
    out = spaced;
    return true;
}

std::string redact(const std::string& url) {
    const size_t start = schemeEnd(url);
    if (start == std::string::npos)
        return url;
    const size_t end = url.find('/', start);
    const std::string authority = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const size_t at = authority.find_last_of('@');
    if (at == std::string::npos)
        return url;
    return url.substr(0, start) + authority.substr(at + 1) + (end == std::string::npos ? "" : url.substr(end));
}

std::string hostOf(const std::string& url) {
    const size_t start = schemeEnd(url);
    if (start == std::string::npos)
        return "";
    const size_t end = url.find('/', start);
    std::string authority = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const size_t at = authority.find_last_of('@');
    if (at != std::string::npos)
        authority = authority.substr(at + 1);
    return url.substr(0, start) + authority;
}

bool parseIndex(const std::string& json, const std::string& indexUrl, Parsed& out) {
    json_error_t error;
    json_t* root = json_loadb(json.data(), json.size(), 0, &error);
    if (!root)
        return false;
    if (!json_is_object(root)) {
        json_decref(root);
        return false;
    }
    // Tinfoil indexes may leave "files" out when they only list more indexes,
    // so a missing "files" is an empty list. Whatever is there must be a list,
    // and an index with neither list is refused.
    const json_t* list = json_object_get(root, "files");
    const json_t* dirs = json_object_get(root, "directories");
    if ((list && !json_is_array(list)) || (!json_is_array(list) && !json_is_array(dirs))) {
        json_decref(root);
        return false;
    }
    const size_t count = json_is_array(list) ? json_array_size(list) : 0;
    Parsed parsed;
    const std::string shown = redact(indexUrl);
    for (size_t i = 0; i < count; ++i) {
        if (parsed.files.size() >= kMaxIndexFiles) {
            parsed.truncated = true;
            break;
        }
        const json_t* item = json_array_get(list, i);
        const json_t* url = json_is_object(item) ? json_object_get(item, "url") : nullptr;
        const json_t* size = json_is_object(item) ? json_object_get(item, "size") : nullptr;
        std::string resolved;
        if (!json_is_string(url) || !json_is_integer(size) || json_integer_value(size) <= 0 ||
            !resolveUrl(indexUrl, json_string_value(url), resolved)) {
            parsed.skipped++;
            continue;
        }
        NameInfo info;
        const std::string name = fileNameOf(resolved);
        const uint64_t base = parseName(name, info) ? baseOf(info.titleId) : 0;
        if (base == 0) {
            parsed.skipped++;
            continue;
        }
        IndexFile file;
        file.url = resolved;
        file.name = name;
        file.size = (uint64_t)json_integer_value(size);
        file.titleId = info.titleId;
        file.base = base;
        file.kind = kindOf(info.titleId);
        file.version = info.version;
        file.nsz = info.nsz;
        file.index = shown;
        parsed.files.push_back(std::move(file));
    }
    for (size_t i = 0; json_is_array(dirs) && i < json_array_size(dirs); ++i) {
        if (parsed.directories.size() >= kMaxDirectories)
            break;
        const json_t* dir = json_array_get(dirs, i);
        std::string resolved;
        if (json_is_string(dir) && resolveUrl(indexUrl, json_string_value(dir), resolved))
            parsed.directories.push_back(resolved);
    }
    json_decref(root);
    out = std::move(parsed);
    return true;
}

namespace {
bool pathExists(const std::string& path) {
    std::error_code ignored;
    return std::filesystem::exists(path, ignored);
}
}  // namespace

bool loadSources(const std::string& file, Sources& out) {
    json_error_t error;
    json_t* root = nullptr;
    // A save that removed the old list and then could not rename the new one leaves the new
    // list in file.tmp, and no file. That copy is the list: take it, and finish the rename.
    const std::string temp = file + ".tmp";
    if (!pathExists(file) && pathExists(temp)) {
        root = json_load_file(temp.c_str(), 0, &error);
        if (root)
            std::rename(temp.c_str(), file.c_str());  // on failure the copy stays in temp
    }
    if (!root)
        root = json_load_file(file.c_str(), 0, &error);
    if (!root)
        return false;
    Sources sources;
    const json_t* urls = json_is_object(root) ? json_object_get(root, "urls") : nullptr;
    for (size_t i = 0; json_is_array(urls) && i < json_array_size(urls); ++i) {
        const json_t* url = json_array_get(urls, i);
        if (json_is_string(url) && httpUrl(json_string_value(url)) && sources.urls.size() < kMaxSourceUrls)
            sources.urls.push_back(json_string_value(url));
    }
    const json_t* all = json_is_object(root) ? json_object_get(root, "show_all") : nullptr;
    sources.showAll = json_is_true(all);
    json_decref(root);
    out = std::move(sources);
    return true;
}

namespace {
int removeFile(const char* path) {
    return std::remove(path);
}
int renameFile(const char* from, const char* to) {
    return std::rename(from, to);
}
}  // namespace

SaveResult saveSources(const std::string& file, const Sources& sources) {
    return saveSourcesWith(file, sources, FileOps{removeFile, renameFile});
}

SaveResult saveSourcesWith(const std::string& file, const Sources& sources, const FileOps& ops) {
    json_t* root = json_object();
    json_t* urls = json_array();
    for (const std::string& url : sources.urls)
        json_array_append_new(urls, json_string(url.c_str()));
    json_object_set_new(root, "urls", urls);
    json_object_set_new(root, "show_all", json_boolean(sources.showAll));
    char* text = json_dumps(root, JSON_INDENT(2));
    json_decref(root);
    if (!text)
        return SaveResult::Unchanged;
    const std::string temp = file + ".tmp";
    FILE* out = std::fopen(temp.c_str(), "wb");
    bool ok = out != nullptr;
    if (ok) {
        const size_t length = std::strlen(text);
        ok = std::fwrite(text, 1, length, out) == length;
        ok = std::fclose(out) == 0 && ok;
    }
    free(text);
    if (!ok) {
        std::remove(temp.c_str());
        return SaveResult::Unchanged;  // failed before the old list was touched
    }
    // sdmc:/ is FAT32, where rename does not overwrite: over the last save it fails with
    // EEXIST, so the old list stayed on the card. Remove first, as install_journal does.
    ops.remove(file.c_str());
    if (ops.rename(temp.c_str(), file.c_str()) == 0)
        return SaveResult::Saved;
    if (pathExists(file)) {
        // The old list is still on the card, and the new one is not kept.
        std::remove(temp.c_str());
        return SaveResult::Unchanged;
    }
    // The old list is gone and the new one is in file.tmp: loadSources takes it at the next read.
    return SaveResult::Pending;
}

void Matches::add(const std::vector<IndexFile>& files) {
    std::unordered_set<std::string> seen;
    for (const IndexFile& known : files_)
        seen.insert(known.url);
    for (const IndexFile& file : files) {
        if (file.base == 0 || files_.size() >= kMaxIndexFiles)
            continue;
        if (!seen.insert(file.url).second)
            continue;
        byBase_[file.base].push_back(files_.size());
        files_.push_back(file);
    }
}

std::vector<const IndexFile*> Matches::of(uint64_t base) const {
    std::vector<const IndexFile*> out;
    const auto found = byBase_.find(base);
    if (found == byBase_.end())
        return out;
    for (size_t index : found->second)
        out.push_back(&files_[index]);
    std::stable_sort(out.begin(), out.end(), [](const IndexFile* a, const IndexFile* b) {
        if (a->version != b->version)
            return a->version > b->version;
        return a->name < b->name;
    });
    return out;
}

bool Matches::has(uint64_t base) const {
    const auto found = byBase_.find(base);
    return found != byBase_.end() && !found->second.empty();
}

std::vector<std::pair<uint64_t, std::string>> gamesOf(const Matches& matches) {
    // base -> (titled by a base file, title)
    std::map<uint64_t, std::pair<bool, std::string>> byBase;
    for (const IndexFile& file : matches.all()) {
        const size_t dot = file.name.find_last_of('.');
        const std::string stem = dot == std::string::npos || dot == 0 ? file.name : file.name.substr(0, dot);
        const bool isBase = file.kind == Kind::Base;
        const auto found = byBase.find(file.base);
        if (found == byBase.end())
            byBase.emplace(file.base, std::make_pair(isBase, stem));
        else if (isBase && !found->second.first)
            found->second = std::make_pair(true, stem);
    }
    std::vector<std::pair<uint64_t, std::string>> out;
    out.reserve(byBase.size());
    for (const auto& [base, named] : byBase)
        out.emplace_back(base, named.second);
    return out;
}

std::string rangeHeader(uint64_t from, uint64_t until) {
    return "Range: bytes=" + std::to_string(from) + "-" + std::to_string(until - 1);
}

std::string cacheName(const std::string& url) {
    uint64_t hash = 1469598103934665603ull;  // FNV-1a, 64 bits
    for (unsigned char c : url) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", (unsigned long long)hash);
    return text;
}

std::string sourceIdOf(const std::string& source) { return cacheName(redact(source)); }

Matches collect(const std::vector<std::string>& urls, const IndexLoader& load) {
    struct Step {
        std::string url;
        std::string source;  // the configured address this index is listed under
        int depth = 0;
    };
    Matches matches;
    std::vector<Step> queue;
    std::unordered_set<std::string> seen;
    for (const std::string& url : urls)
        if (seen.insert(url).second)
            queue.push_back({url, url, 0});
    for (size_t at = 0; at < queue.size(); at++) {
        const Step step = queue[at];
        std::string json;
        Parsed parsed;
        if (!load(step.url, json) || !parseIndex(json, step.url, parsed))
            continue;
        const std::string id = sourceIdOf(step.source);
        for (IndexFile& file : parsed.files)
            file.source = id;
        matches.add(parsed.files);
        if (step.depth >= kMaxDirectoryDepth)
            continue;
        for (const std::string& directory : parsed.directories)
            if (queue.size() < kMaxDirectories * kMaxSourceUrls && seen.insert(directory).second)
                queue.push_back({directory, step.source, step.depth + 1});
    }
    return matches;
}

}  // namespace library::files
