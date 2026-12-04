#include "Ports.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <jansson.h>
#include <mbedtls/md.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <system_error>

#include "emu/PathUtf8.hpp"
#include "emu/ReplaceFile.hpp"
#include "emu/ResumeState.hpp"

namespace ports {

namespace fs = std::filesystem;
using emu::fromUtf8;
using emu::toUtf8;

const char* const kCatalogUrl = "https://switch.cdn.fortheusers.org/repo.json";

std::string partPath(const std::string& id, const std::string& card) {
    return card + "/equinox/ports/" + id + ".zip.part";
}

namespace {

constexpr const char* kServer = "https://switch.cdn.fortheusers.org/";
constexpr uint64_t kSpareSpace = 32 << 20;
constexpr size_t kBlock = 256 << 10;

using Json = std::unique_ptr<json_t, void (*)(json_t*)>;
Json own(json_t* json) { return Json(json, [](json_t* j) { json_decref(j); }); }

std::string text(const json_t* object, const char* key) {
    const json_t* value = json_object_get(object, key);
    return json_is_string(value) ? json_string_value(value) : "";
}

uint64_t number(const json_t* object, const char* key) {
    const json_int_t value = json_integer_value(json_object_get(object, key));
    return value > 0 ? static_cast<uint64_t>(value) : 0;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool isProgram(const std::string& path) {
    return path.size() > 4 && lower(path.substr(path.size() - 4)) == ".nro";
}

// Where the port's own files are kept while and after it installs.
struct Places {
    std::string zip, staging, record, nextRecord;
    Places(const std::string& card, const std::string& id) {
        const std::string base = card + "/equinox/ports/" + id;
        zip = partPath(id, card);
        staging = base + ".new";
        record = base + ".json";
        nextRecord = base + ".new.json";
    }
};

bool exists(const std::string& path) {
    std::error_code ec;
    return fs::exists(fromUtf8(path), ec);
}

bool erase(const std::string& path) {
    std::error_code ec;
    fs::remove(fromUtf8(path), ec);
    return !ec;
}

void eraseAll(const std::string& path) {
    std::error_code ec;
    fs::remove_all(fromUtf8(path), ec);
}

// Every block of the file; false when it cannot be read or `use` stops it.
bool readBlocks(const std::string& path, const std::function<bool(const char*, size_t)>& use) {
    std::ifstream in(fromUtf8(path), std::ios::binary);
    std::vector<char> block(kBlock);
    while (in.good()) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        if (in.gcount() > 0 && !use(block.data(), static_cast<size_t>(in.gcount()))) return false;
    }
    return in.eof();
}

std::string md5Of(const std::string& path, const std::function<bool()>& keepGoing) {
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);
    unsigned char sum[16] = {};
    const bool ok = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_MD5), 0) == 0 &&
                    mbedtls_md_starts(&md) == 0 &&
                    readBlocks(path,
                               [&](const char* data, size_t size) {
                                   return keepGoing() &&
                                          mbedtls_md_update(&md, reinterpret_cast<const unsigned char*>(data), size) == 0;
                               }) &&
                    mbedtls_md_finish(&md, sum) == 0;
    mbedtls_md_free(&md);
    std::string hex;
    char two[3];
    for (unsigned char byte : sum) {
        std::snprintf(two, sizeof two, "%02x", byte);
        hex += two;
    }
    return ok ? hex : "";
}

std::optional<uint32_t> crcOf(const std::string& path) {
    uLong crc = crc32(0, nullptr, 0);
    if (!readBlocks(path, [&crc](const char* data, size_t size) {
            crc = crc32(crc, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(size));
            return true;
        }))
        return std::nullopt;
    return static_cast<uint32_t>(crc);
}

std::optional<Installed> readRecord(const std::string& path) {
    const Json root = own(json_load_file(path.c_str(), 0, nullptr));
    const json_t* files = json_object_get(root.get(), "files");
    if (!json_is_array(files)) return std::nullopt;
    Installed record{text(root.get(), "version"), text(root.get(), "program"), {}};
    size_t i;
    const json_t* file;
    json_array_foreach(files, i, file) {
        const std::string mode = text(file, "mode"), where = text(file, "path");
        // Read back from the card: it decides what is deleted.
        if (mode.size() != 1 || !allowed(where)) return std::nullopt;
        record.files.push_back({mode[0], where, static_cast<uint32_t>(number(file, "crc"))});
    }
    return record;
}

bool writeRecord(const std::string& path, const Installed& record) {
    const Json root = own(json_object());
    json_object_set_new(root.get(), "version", json_string(record.version.c_str()));
    json_object_set_new(root.get(), "program", json_string(record.program.c_str()));
    json_t* files = json_array();
    for (const File& file : record.files)
        json_array_append_new(files, json_pack("{s:s%, s:s, s:I}", "mode", &file.mode, size_t{1}, "path",
                                               file.path.c_str(), "crc", static_cast<json_int_t>(file.crc)));
    json_object_set_new(root.get(), "files", files);
    const std::string tmp = path + ".tmp";
    std::error_code ec;
    if (json_dump_file(root.get(), tmp.c_str(), JSON_COMPACT) == 0) {
        fs::rename(fromUtf8(tmp), fromUtf8(path), ec);
        if (!ec) return true;
    }
    erase(tmp);
    return false;
}

const File* fileOf(const std::optional<Installed>& record, const std::string& path) {
    if (record)
        for (const File& file : record->files)
            if (file.path == path) return &file;
    return nullptr;
}

// Still as the install wrote it. The player has nothing in a program.
bool untouched(const File& file, const std::string& card) {
    return isProgram(file.path) || crcOf(card + "/" + file.path) == file.crc;
}

void removeEmptyFolders(const std::string& card, const std::string& path) {
    std::error_code ec;
    for (fs::path folder = fromUtf8(path).parent_path(); folder.has_parent_path(); folder = folder.parent_path())
        if (!fs::remove(fromUtf8(card) / folder, ec)) return;  // has something in it
}

// Puts what was unpacked in place. Can be cut short and done again.
bool swap(const Places& places, const std::string& card) {
    const std::string backup = places.record + ".old";
    const std::optional<Installed> next = readRecord(places.nextRecord),
                                   old = readRecord(exists(places.record) ? places.record : backup);
    if (!next) return false;
    std::set<std::string> kept;
    for (const File& file : next->files) {
        kept.insert(file.path);
        const std::string staged = places.staging + "/" + file.path, target = card + "/" + file.path;
        if (!exists(staged)) continue;  // already there
        if (exists(target)) {
            const File* before = fileOf(old, file.path);
            if (file.mode == 'G' || !before || !untouched(*before, card)) continue;
            if (!erase(target)) return false;
        }
        std::error_code ec;
        fs::create_directories(fromUtf8(target).parent_path(), ec);
        fs::rename(fromUtf8(staged), fromUtf8(target), ec);
        if (ec) return false;
    }
    if (old)
        for (const File& file : old->files)
            if (!kept.count(file.path) && file.mode != 'E' && exists(card + "/" + file.path) && untouched(file, card)) {
                erase(card + "/" + file.path);
                removeEmptyFolders(card, file.path);
            }
    if (!emu::replaceKeepingBackup(fromUtf8(places.nextRecord), fromUtf8(places.record), fromUtf8(backup)))
        return false;
    eraseAll(places.staging);
    return true;
}

struct ArchiveReader {
    archive* a = archive_read_new();
    explicit ArchiveReader(const std::string& path) {
        archive_read_support_format_zip_seekable(a);
        open = archive_read_open_filename(a, path.c_str(), kBlock) == ARCHIVE_OK;
    }
    ~ArchiveReader() { archive_read_free(a); }
    ArchiveReader(const ArchiveReader&) = delete;
    ArchiveReader& operator=(const ArchiveReader&) = delete;

    // The next entry's name, or nothing at the end.
    std::optional<std::string> next() {
        archive_entry* entry = nullptr;
        status = open ? archive_read_next_header(a, &entry) : ARCHIVE_FATAL;
        if (status != ARCHIVE_OK && status != ARCHIVE_WARN) return std::nullopt;
        const char* name = archive_entry_pathname_utf8(entry);
        if (!name) name = archive_entry_pathname(entry);
        return name ? name : "";
    }
    // libarchive checks each file's size and CRC as it reads its end.
    bool read(const std::function<bool(const void*, size_t)>& use) {
        const void* data;
        size_t size;
        la_int64_t offset;
        while ((status = archive_read_data_block(a, &data, &size, &offset)) == ARCHIVE_OK)
            if (size > 0 && !use(data, size)) return false;
        return status == ARCHIVE_EOF;
    }
    bool atEnd() const { return status == ARCHIVE_EOF; }

  private:
    bool open = false;
    int status = ARCHIVE_OK;
};

std::optional<std::vector<File>> manifestOf(const std::string& zip, Error& error) {
    ArchiveReader in(zip);
    while (const auto name = in.next()) {
        if (*name != "manifest.install") continue;
        std::string manifest;
        error = in.read([&manifest](const void* data, size_t size) {
            manifest.append(static_cast<const char*>(data), size);
            return manifest.size() < (4u << 20);
        }) ? Error::Refused : Error::Damaged;
        return error == Error::Refused ? parseManifest(manifest) : std::nullopt;
    }
    error = in.atEnd() ? Error::Refused : Error::Damaged;
    return std::nullopt;
}

Error unpack(const Package& package, const Places& places, const std::function<bool(uint64_t)>& unpacked) {
    Error error = Error::None;
    auto files = manifestOf(places.zip, error);
    if (!files) return error;
    std::map<std::string, File*> wanted;
    for (File& file : *files) wanted[file.path] = &file;
    if (!wanted.count(package.program)) return Error::Refused;

    eraseAll(places.staging);
    uint64_t written = 0;
    ArchiveReader in(places.zip);
    while (const auto name = in.next()) {
        const auto found = wanted.find(*name);
        if (found == wanted.end()) continue;
        const fs::path target = fromUtf8(places.staging + "/" + *name);
        std::error_code ec;
        fs::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary);
        uLong crc = crc32(0, nullptr, 0);
        bool stopped = false;
        const bool whole = in.read([&](const void* data, size_t size) {
            out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            crc = crc32(crc, static_cast<const Bytef*>(data), static_cast<uInt>(size));
            written += size;
            stopped = !unpacked(written);
            return out.good() && !stopped;
        });
        out.close();
        if (stopped) return Error::Cancelled;
        if (!out) return Error::Disk;
        if (!whole) return Error::Damaged;
        found->second->crc = static_cast<uint32_t>(crc);
        wanted.erase(found);
    }
    if (!in.atEnd() || !wanted.empty()) return Error::Damaged;
    return writeRecord(places.nextRecord, {package.version, package.program, *files}) ? Error::None : Error::Disk;
}

}  // namespace

const std::vector<Port>& all() {
    static const std::vector<Port> ports = {
        {"2048", "2048", "MIT"},
        {"Clanbomber", "ClanBomber", "GPLv2"},
        {"OpenTTD", "OpenTTD", "GPLv2"},
        {"PixelWheels", "Pixel Wheels", "GPLv3"},
        {"Triplane_Turmoil", "Triplane Turmoil", "GPLv3"},
        {"DevilutionX", "DevilutionX", "Unlicense", "Diablo", "diabdat.mpq", "switch/devilutionx-switch"},
        {"fheroes2", "fheroes2", "GPLv2", "Heroes of Might and Magic II", "ANIM, DATA, MAPS, MUSIC",
         "switch/fheroes2"},
        {"gzdoom", "GZDoom", "GPLv3", "Doom", "doom.wad / doom2.wad", "switch/gzdoom/iwads",
         "switch/gzdoom_launcher.nro"},
        {"openrct2", "OpenRCT2", "GPLv3", "RollerCoaster Tycoon 2", "", "switch/openrct2/rct2"},
    };
    return ports;
}

const Port* find(const std::string& id) {
    for (const Port& port : all())
        if (id == port.id) return &port;
    return nullptr;
}

std::string imageUrl(const std::string& id) { return kServer + ("packages/" + id) + "/screen.png"; }
std::string imagePath(const std::string& id) { return kCard + ("/equinox/ports/" + id) + ".png"; }

std::map<std::string, Package> parseCatalog(const std::string& json) {
    std::map<std::string, Package> found;
    const Json root = own(json_loadb(json.data(), json.size(), 0, nullptr));
    size_t i;
    const json_t* item;
    json_array_foreach(json_object_get(root.get(), "packages"), i, item) {
        const Port* port = find(text(item, "name"));
        if (!port) continue;
        Package package{port->id, text(item, "version"), lower(text(item, "md5")), text(item, "binary")};
        if (port->program) package.program = port->program;
        package.program.erase(0, package.program.find_first_not_of('/'));
        package.download = number(item, "filesize") << 10;
        package.unpacked = number(item, "extracted") << 10;
        if (package.md5.size() == 32 && isProgram(package.program)) found[package.id] = package;
    }
    return found;
}

std::string toJson(const Package& p) {
    const Json root = own(json_pack("{s:s, s:s, s:s, s:s, s:s, s:I, s:I}", "part", partPath(p.id).c_str(), "id", p.id.c_str(), "version",
                                    p.version.c_str(), "md5", p.md5.c_str(), "program", p.program.c_str(), "download",
                                    static_cast<json_int_t>(p.download), "unpacked",
                                    static_cast<json_int_t>(p.unpacked)));
    char* dump = json_dumps(root.get(), JSON_COMPACT);
    const std::string out = dump ? dump : "";
    free(dump);
    return out;
}

std::optional<Package> parsePackage(const std::string& json) {
    const Json root = own(json_loads(json.c_str(), 0, nullptr));
    Package p{text(root.get(), "id"),      text(root.get(), "version"),  text(root.get(), "md5"),
              text(root.get(), "program"), number(root.get(), "download"), number(root.get(), "unpacked")};
    return find(p.id) && !p.md5.empty() ? std::optional<Package>(p) : std::nullopt;
}

bool allowed(const std::string& path) {
    std::vector<std::string> parts;
    std::istringstream in(path);
    for (std::string part; std::getline(in, part, '/');) parts.push_back(lower(part));
    if (parts.size() < 2 || path.back() == '/' || parts[0] != "switch" || parts[1].rfind("equinox", 0) == 0)
        return false;
    return std::all_of(parts.begin(), parts.end(), [](const std::string& part) {
        // The card's file system drops dots and spaces at the end of a name.
        return !part.empty() && part.back() != '.' && part.back() != ' ' &&
               part.find_first_of("\\:*?\"<>|") == std::string::npos &&
               std::none_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; });
    });
}

std::optional<std::vector<File>> parseManifest(const std::string& manifest) {
    std::vector<File> files;
    std::istringstream in(manifest);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 4 || std::string("UEG").find(line[0]) == std::string::npos) continue;
        const std::string path = line.substr(3);
        if (!allowed(path)) return std::nullopt;
        files.push_back({line[0], path});
    }
    return files.empty() ? std::nullopt : std::optional<std::vector<File>>(files);
}

std::optional<Installed> installed(const std::string& id, const std::string& card) {
    return readRecord(Places(card, id).record);
}

Result install(const Package& package, const Progress& progress, const std::string& card) {
    const std::string part = partPath(package.id, card);
    std::error_code ec;
    fs::create_directories(fromUtf8(part).parent_path(), ec);

    // With the control file beside it, only a piece of the zip is there.
    if (!exists(part) || exists(part + ".resume")) {
        const uint64_t have = exists(part) ? fs::file_size(fromUtf8(part), ec) : 0;
        const fs::space_info space = fs::space(fromUtf8(card), ec);
        if (!ec && space.available + have < package.download + package.unpacked + kSpareSpace) return {Error::Disk};

        bool stopped = false;
        const ResumableResult download = httpGetResumable(
            kServer + ("zips/" + package.id) + ".zip", part, [&](uint64_t done, uint64_t) {
                stopped = !progress(std::min(done, package.download), package.download + package.unpacked);
                return !stopped;
            });
        if (!download.ok)
            return {stopped                ? Error::Cancelled
                    : download.writeFailed ? Error::Disk
                                           : Error::Network,
                    download.status};
    }
    return {place(package, progress, card)};
}

Error place(const Package& package, const Progress& progress, const std::string& card) {
    const Places places(card, package.id);
    // An earlier one that could not finish.
    if (exists(places.nextRecord) && !swap(places, card)) erase(places.nextRecord);

    // Both halves count in the bar: what came down and what is written.
    const uint64_t total = package.download + package.unpacked;
    const auto report = [&](uint64_t written) { return progress(std::min(package.download + written, total), total); };

    bool stopped = false;
    const std::string md5 = md5Of(places.zip, [&] { return !(stopped = !report(0)); });
    if (stopped) return Error::Cancelled;
    const Error error = md5 == package.md5 ? unpack(package, places, report) : Error::Damaged;
    if (error != Error::None) eraseAll(places.staging);
    if (error == Error::Cancelled || error == Error::Disk) return error;
    discard(package.id, card);
    if (error != Error::None) return error;
    return swap(places, card) ? Error::None : Error::Disk;
}

void discard(const std::string& id, const std::string& card) {
    const std::string part = partPath(id, card);
    erase(part);
    emu::removeResume(part);
}

void recover(const std::string& card) {
    for (const Port& port : all()) {
        const Places places(card, port.id);
        // The record is written last: with it, everything was unpacked.
        if (exists(places.nextRecord)) swap(places, card);
        else if (exists(places.staging)) eraseAll(places.staging);
    }
}

bool remove(const std::string& id, const std::string& card) {
    const Places places(card, id);
    const std::optional<Installed> record = readRecord(places.record);
    if (!record) return false;
    for (const File& file : record->files) {
        const std::string path = card + "/" + file.path;
        if (file.mode == 'E' || !exists(path) || !untouched(file, card)) continue;
        if (!erase(path)) return false;
        removeEmptyFolders(card, file.path);
    }
    return erase(places.record);
}

}  // namespace ports
