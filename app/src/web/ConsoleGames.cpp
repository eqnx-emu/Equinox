//
//  ConsoleGames.cpp
//  Equinox
//

#include "ConsoleGames.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>

#if defined(PLATFORM_SWITCH)
#include <switch.h>

#include <switch-ipcext.h>
#else
#include "emu/PathUtf8.hpp"

#include <filesystem>
#include <fstream>
#endif

namespace consolegames {

std::string folderName(const std::string& text) {
    std::string out;
    for (unsigned char c : text) {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|')
            out += '_';
        else
            out += (char)c;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    if (out.size() > 120)
        out.resize(120);
    return out.empty() ? "_" : out;
}

static std::string hex(uint64_t id) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llX", (unsigned long long)id);
    return text;
}

#if defined(PLATFORM_SWITCH)

namespace {

struct Ns {
    const bool ok = R_SUCCEEDED(nsInitialize());
    ~Ns() {
        if (ok)
            nsExit();
    }
};

struct Ncm {
    const bool ok = R_SUCCEEDED(ncmInitialize());
    ~Ncm() {
        if (ok)
            ncmExit();
    }
};

Storage storageOf(u64 id) {
    switch (id) {
    case NcmStorageId_SdCard: return Storage::Sd;
    case NcmStorageId_BuiltInUser: return Storage::Nand;
    case NcmStorageId_GameCard: return Storage::Card;
    default: return Storage::Other;
    }
}

// The game's record: which content it is made of and where each is.
bool records(uint64_t game, std::vector<NsExtContentStorageMetaKey>& out) {
    out.clear();
    NsExtContentStorageMetaKey page[16];
    for (;;) {
        u32 count = 0;
        if (R_FAILED(nsextListApplicationRecordContentMeta(out.size(), game, page, 16, &count)))
            return false;
        out.insert(out.end(), page, page + count);
        if (count < 16)
            return true;
    }
}

// The NCAs of one content meta.
std::vector<NcmContentInfo> contentInfos(NcmContentMetaDatabase& db, const NcmContentMetaKey& key) {
    std::vector<NcmContentInfo> infos;
    NcmContentInfo page[16];
    for (;;) {
        s32 written = 0;
        if (R_FAILED(ncmContentMetaDatabaseListContentInfo(&db, &written, page, 16, &key, (s32)infos.size())))
            break;
        infos.insert(infos.end(), page, page + written);
        if (written < 16)
            break;
    }
    return infos;
}

}  // namespace

Usage usage(uint64_t id) {
    Usage u;
    const Ns ns;
    // libnx leaves the reply opaque; libnx-ipcext names its fields.
    NsExtApplicationOccupiedSize sizes{};
    static_assert(sizeof sizes == sizeof(NsApplicationOccupiedSize));
    if (!ns.ok || R_FAILED(nsCalculateApplicationOccupiedSize(id, (NsApplicationOccupiedSize*)&sizes)))
        return u;
    u.known = true;
    for (const NsExtApplicationOccupiedSizeEntity& e : sizes.entities) {
        const uint64_t total = e.app_size + e.patch_size + e.add_on_content_size;
        if (e.storage_id == NcmStorageId_SdCard)
            u.sd += total;
        else if (e.storage_id == NcmStorageId_BuiltInUser)
            u.nand += total;
        u.base += e.app_size;
        u.update += e.patch_size;
        u.dlc += e.add_on_content_size;
    }
    return u;
}

std::vector<Content> contents(uint64_t game) {
    std::vector<Content> out;
    const Ns ns;
    const Ncm ncm;
    std::vector<NsExtContentStorageMetaKey> keys;
    if (!ns.ok || !ncm.ok || !records(game, keys))
        return out;
    for (const NsExtContentStorageMetaKey& r : keys) {
        Content c;
        c.id = r.meta_key.id;
        c.version = r.meta_key.version;
        c.storage = storageOf(r.storage_id);
        switch (r.meta_key.type) {
        case NcmContentMetaType_Application: c.kind = Kind::Base; break;
        case NcmContentMetaType_Patch: c.kind = Kind::Update; break;
        case NcmContentMetaType_AddOnContent: c.kind = Kind::Dlc; break;
        default: continue;  // deltas and the like: not shown
        }
        NcmContentMetaDatabase db;
        if (R_SUCCEEDED(ncmOpenContentMetaDatabase(&db, (NcmStorageId)r.storage_id))) {
            for (const NcmContentInfo& info : contentInfos(db, r.meta_key)) {
                u64 size = 0;
                ncmContentInfoSizeToU64(&info, &size);
                c.size += size;
            }
            ncmContentMetaDatabaseClose(&db);
        }
        out.push_back(c);
    }
    return out;
}

bool remove(uint64_t game, uint64_t content, std::string& error) {
    const Ns ns;
    if (!ns.ok) {
        error = "ns";
        return false;
    }
    if (content == 0) {
        // As the console's own "Delete software": the saves stay.
        const Result rc = nsDeleteApplicationCompletely(game);
        if (R_FAILED(rc)) {
            error = "delete_failed " + std::to_string(rc);
            return false;
        }
        return true;
    }

    const Ncm ncm;
    std::vector<NsExtContentStorageMetaKey> keys;
    if (!ncm.ok || !records(game, keys)) {
        error = "record";
        return false;
    }
    const auto it = std::find_if(keys.begin(), keys.end(), [content](const NsExtContentStorageMetaKey& r) {
        return r.meta_key.id == content && (r.meta_key.type == NcmContentMetaType_Patch ||
                                            r.meta_key.type == NcmContentMetaType_AddOnContent);
    });
    if (it == keys.end()) {
        error = "not_found";
        return false;
    }
    const NsExtContentStorageMetaKey gone = *it;
    std::vector<NsExtContentStorageMetaKey> rest;
    for (const NsExtContentStorageMetaKey& r : keys)
        if (!(r.meta_key.id == gone.meta_key.id && r.meta_key.version == gone.meta_key.version &&
              r.meta_key.type == gone.meta_key.type && r.storage_id == gone.storage_id))
            rest.push_back(r);
    if (rest.empty()) {
        error = "last_content";
        return false;
    }

    // The record first: the game no longer points at what goes. If that
    // fails nothing was touched; the old record is put back otherwise.
    Result rc = nsextDeleteApplicationRecord(game);
    if (R_FAILED(rc)) {
        error = "record_delete " + std::to_string(rc);
        return false;
    }
    rc = nsextPushApplicationRecord(game, NsExtApplicationEvent_Present, rest.data(), rest.size());
    if (R_FAILED(rc)) {
        const Result back = nsextPushApplicationRecord(game, NsExtApplicationEvent_Present, keys.data(), keys.size());
        // Not put back: the game left HOME, its content still on the card.
        error = R_FAILED(back) ? "record_lost " + std::to_string(rc) + " " + std::to_string(back)
                               : "record_push " + std::to_string(rc);
        return false;
    }

    // Then its files and its entry in the content database.
    NcmContentMetaDatabase db;
    NcmContentStorage storage;
    const NcmStorageId where = (NcmStorageId)gone.storage_id;
    if (R_FAILED(ncmOpenContentMetaDatabase(&db, where))) {
        error = "database";
        return false;
    }
    if (R_FAILED(ncmOpenContentStorage(&storage, where))) {
        ncmContentMetaDatabaseClose(&db);
        error = "storage";
        return false;
    }
    // The game no longer uses them: what cannot go is said, not hidden.
    std::string left;
    for (const NcmContentInfo& info : contentInfos(db, gone.meta_key)) {
        if (R_SUCCEEDED(ncmContentStorageDelete(&storage, &info.content_id)))
            continue;
        char id[33];
        for (int i = 0; i < 16; i++)
            std::snprintf(id + i * 2, 3, "%02x", info.content_id.c[i]);
        left += std::string(left.empty() ? "" : ",") + id;
    }
    rc = ncmContentMetaDatabaseRemove(&db, &gone.meta_key);
    if (R_SUCCEEDED(rc))
        rc = ncmContentMetaDatabaseCommit(&db);
    ncmContentStorageClose(&storage);
    ncmContentMetaDatabaseClose(&db);
    if (R_FAILED(rc) || !left.empty()) {
        // Gone from the game, some of it still on the card.
        error = "partial";
        if (R_FAILED(rc))
            error += " database " + std::to_string(rc);
        if (!left.empty())
            error += " left " + left;
        return false;
    }
    return true;
}

bool running(uint64_t game) {
    if (R_FAILED(pmdmntInitialize()))
        return false;
    u64 pid = 0, program = 0;
    const bool found = R_SUCCEEDED(pmdmntGetApplicationProcessId(&pid));
    pmdmntExit();
    if (!found || R_FAILED(pminfoInitialize()))
        return false;
    const bool known = R_SUCCEEDED(pminfoGetProgramId(&program, pid));
    pminfoExit();
    // An update runs as its game: one program ID for both.
    return known && program == game;
}

namespace {

std::string ownerOf(const FsSaveDataInfo& info) {
    if (info.save_data_type == FsSaveDataType_Device)
        return "Console";
    AccountProfile profile;
    AccountProfileBase base{};
    std::string name;
    if (R_SUCCEEDED(accountGetProfile(&profile, info.uid))) {
        if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base)))
            name.assign(base.nickname, strnlen(base.nickname, sizeof base.nickname));
        accountProfileClose(&profile);
    }
    char uid[40];
    std::snprintf(uid, sizeof uid, "%016llX%016llX", (unsigned long long)info.uid.uid[1],
                  (unsigned long long)info.uid.uid[0]);
    return name.empty() ? uid : folderName(name) + " (" + std::string(uid).substr(0, 8) + ")";
}

}  // namespace

std::vector<web::ZipStream::Root> saveRoots(std::optional<uint64_t> game,
                                            const std::function<std::string(uint64_t)>& titleOf) {
    std::vector<web::ZipStream::Root> roots;
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User)))
        return roots;
    const bool account = R_SUCCEEDED(accountInitialize(AccountServiceType_Application));
    std::vector<FsSaveDataInfo> saves;
    for (;;) {
        FsSaveDataInfo info;
        s64 read = 0;
        if (R_FAILED(fsSaveDataInfoReaderRead(&reader, &info, 1, &read)) || read == 0)
            break;
        if (info.save_data_type != FsSaveDataType_Account && info.save_data_type != FsSaveDataType_Device)
            continue;
        if (game && info.application_id != *game)
            continue;
        saves.push_back(info);
    }
    fsSaveDataInfoReaderClose(&reader);
    std::sort(saves.begin(), saves.end(),
              [](const FsSaveDataInfo& a, const FsSaveDataInfo& b) { return a.application_id < b.application_id; });

    for (const FsSaveDataInfo& info : saves) {
        const std::string prefix =
            folderName(titleOf(info.application_id)) + " [" + hex(info.application_id) + "]/" +
            (account ? ownerOf(info) : (info.save_data_type == FsSaveDataType_Device ? std::string("Console") : "User")) +
            "/";
        FsSaveDataAttribute attr{};
        attr.application_id = info.application_id;
        attr.uid = info.uid;
        attr.system_save_data_id = info.system_save_data_id;
        attr.save_data_type = info.save_data_type;
        attr.save_data_rank = info.save_data_rank;
        attr.save_data_index = info.save_data_index;
        // A name of its own: two backups may read at once.
        static std::atomic<unsigned> mounts{0};
        auto device = std::make_shared<std::string>();
        roots.push_back({prefix,
                         [attr, device](std::string& dir, std::string& error) {
                             // Read-only: a backup never writes into a save.
                             FsFileSystem fs;
                             const Result rc = fsOpenReadOnlySaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
                             if (R_FAILED(rc)) {
                                 error = "mount " + std::to_string(rc);
                                 return false;
                             }
                             *device = "eqxsave" + std::to_string(mounts++ % 1000);
                             if (fsdevMountDevice(device->c_str(), fs) < 0) {
                                 fsFsClose(&fs);
                                 device->clear();
                                 error = "mount";
                                 return false;
                             }
                             dir = *device + ":/";
                             return true;
                         },
                         [device] {
                             if (!device->empty())
                                 fsdevUnmountDevice(device->c_str());
                             device->clear();
                         }});
    }
    if (account)
        accountExit();
    return roots;
}

#else

// Made up, as switchgames' PC games: sizes, an update and DLC for some, and
// saves in a temporary folder.
namespace {
std::mutex gMutex;
std::set<uint64_t> gGone;

std::filesystem::path fakeSaves() { return std::filesystem::temp_directory_path() / "eqx-fake-saves"; }
}  // namespace

Usage usage(uint64_t id) {
    Usage u;
    u.known = true;
    u.base = (1 + id % 7) * 700ull * 1024 * 1024;
    u.update = id % 3 == 0 ? 300ull * 1024 * 1024 : 0;
    u.dlc = id % 4 == 0 ? 120ull * 1024 * 1024 : 0;
    (id % 2 ? u.nand : u.sd) = u.base + u.update + u.dlc;
    return u;
}

std::vector<Content> contents(uint64_t game) {
    const Usage u = usage(game);
    const uint64_t base = 0x0100000000010000ull + (game << 16);
    const Storage where = u.nand ? Storage::Nand : Storage::Sd;
    std::lock_guard<std::mutex> lock(gMutex);
    std::vector<Content> out{{base, Kind::Base, 0, where, u.base}};
    if (u.update && !gGone.count(base + 0x800))
        out.push_back({base + 0x800, Kind::Update, 65536 * 3, where, u.update});
    if (u.dlc) {
        for (uint64_t i = 1; i <= 2; i++)
            if (!gGone.count(base + 0x1000 + i))
                out.push_back({base + 0x1000 + i, Kind::Dlc, 0, where, u.dlc / 2});
    }
    return out;
}

bool running(uint64_t) { return false; }

bool remove(uint64_t game, uint64_t content, std::string& error) {
    (void)game;
    if (content == 0) {
        error = "pc";  // switchgames' list on a PC is fixed
        return false;
    }
    std::lock_guard<std::mutex> lock(gMutex);
    gGone.insert(content);
    return true;
}

std::vector<web::ZipStream::Root> saveRoots(std::optional<uint64_t> game,
                                            const std::function<std::string(uint64_t)>& titleOf) {
    namespace fs = std::filesystem;
    std::vector<web::ZipStream::Root> roots;
    for (uint64_t id = 0; id < 12; id++) {
        if ((game && *game != id) || id % 5 == 4)
            continue;  // some games have no save
        for (const char* owner : {"Luiz", "Console"}) {
            if (std::string(owner) == "Console" && id % 2)
                continue;
            const fs::path dir = fakeSaves() / hex(id) / owner;
            std::error_code ec;
            if (!fs::exists(dir / "save.dat", ec)) {
                fs::create_directories(dir / "slots", ec);
                std::ofstream(dir / "save.dat", std::ios::binary) << std::string(4096 + id * 1000, (char)('a' + id));
                std::ofstream(dir / "slots" / "slot1.bin", std::ios::binary) << "slot " << id;
            }
            const std::string path = emu::toUtf8(dir);
            roots.push_back({folderName(titleOf(id)) + " [" + hex(id) + "]/" + owner + "/",
                             [path](std::string& out, std::string&) {
                                 out = path;
                                 return true;
                             },
                             nullptr});
        }
    }
    return roots;
}

#endif

}  // namespace consolegames
