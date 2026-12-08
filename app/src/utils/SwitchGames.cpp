#include "SwitchGames.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstring>

#if defined(PLATFORM_SWITCH)
#include <switch.h>

#include <memory>
#else
#include <cstdlib>
#include <fstream>
#include <iterator>
#endif

namespace switchgames {

bool isPlayable(uint64_t id) {
    const auto ids = list();
    return (!ids || std::find(ids->begin(), ids->end(), id) != ids->end()) && isHere(id);
}

void expandTitles(uint8_t* nacp) {
    constexpr size_t kEntry = 0x300, kSlots = 16, kPacked = 32, kFormat = 0x3215;
    if (nacp[kFormat] != 1) return;
    uint16_t size = 0;
    std::memcpy(&size, nacp, sizeof size);
    if (size == 0 || size > kEntry * kSlots - sizeof size) return;

    std::vector<uint8_t> titles(kEntry * kPacked);
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return;
    stream.next_in = nacp + sizeof size;
    stream.avail_in = size;
    stream.next_out = titles.data();
    stream.avail_out = static_cast<uInt>(titles.size());
    const int result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (result != Z_STREAM_END) return;

    const auto named = [&titles](size_t slot) { return titles[slot * kEntry] != 0; };
    size_t first = 0;
    while (first < kPacked && !named(first)) first++;
    std::memcpy(nacp, titles.data(), kEntry * kSlots);
    // Only a language newer than the old slots: better than no name.
    if (first >= kSlots && first < kPacked) std::memcpy(nacp, &titles[first * kEntry], kEntry);
    nacp[kFormat] = 0;
}

#if defined(PLATFORM_SWITCH)

namespace {

struct Ns {
    const bool ok = R_SUCCEEDED(nsInitialize());
    ~Ns() {
        if (ok) nsExit();
    }
};

// The size of what was read, or 0.
size_t readControl(uint64_t id, NsApplicationControlData& data) {
    u64 size = 0;
    if (hosversionAtLeast(19, 0, 0)) {
        // 0xFF: without resizing the icon, which is slow on newer firmware.
        u32 unknown = 0;
        if (R_SUCCEEDED(nsGetApplicationControlData2(NsApplicationControlSource_Storage, id, &data, sizeof data, 0xFF, 0,
                                                     &size, &unknown)) &&
            size > sizeof data.nacp && size <= sizeof data)
            return size;
    }
    if (R_FAILED(nsGetApplicationControlData(NsApplicationControlSource_Storage, id, &data, sizeof data, &size)) ||
        size < sizeof data.nacp || size > sizeof data)
        return 0;
    return size;
}

std::string text(const char* s, size_t max) { return std::string(s, strnlen(s, max)); }

bool isInGameCard(uint64_t id) {
    FsDeviceOperator slot;
    if (R_FAILED(fsOpenDeviceOperator(&slot))) return true;
    bool inserted = false;
    const bool asked = R_SUCCEEDED(fsDeviceOperatorIsGameCardInserted(&slot, &inserted));
    fsDeviceOperatorClose(&slot);
    if (!asked) return true;
    if (!inserted) return false;

    if (R_FAILED(ncmInitialize())) return true;
    bool found = true;
    NcmContentMetaDatabase games;
    if (R_SUCCEEDED(ncmOpenContentMetaDatabase(&games, NcmStorageId_GameCard))) {
        NcmApplicationContentMetaKey keys[16];
        s32 total = 0, written = 0;
        if (R_SUCCEEDED(ncmContentMetaDatabaseListApplication(&games, &total, &written, keys, 16,
                                                              NcmContentMetaType_Application)))
            found = std::any_of(keys, keys + written, [id](const auto& key) { return key.application_id == id; });
        ncmContentMetaDatabaseClose(&games);
    }
    ncmExit();
    return found;
}

}  // namespace

std::optional<std::vector<uint64_t>> list() {
    const Ns ns;
    if (!ns.ok) return std::nullopt;
    std::vector<uint64_t> ids;
    std::vector<NsApplicationRecord> page(64);
    for (;;) {
        s32 count = 0;
        if (R_FAILED(nsListApplicationRecord(page.data(), static_cast<s32>(page.size()), static_cast<s32>(ids.size()),
                                             &count)))
            return std::nullopt;
        if (count <= 0) return ids;
        for (s32 i = 0; i < count; i++) ids.push_back(page[i].application_id);
    }
}

Game read(uint64_t id) {
    Game game;
    game.id = id;
    const Ns ns;
    auto data = std::make_unique<NsApplicationControlData>();
    if (ns.ok && readControl(id, *data)) {
        expandTitles(reinterpret_cast<uint8_t*>(&data->nacp));
        NacpLanguageEntry* entry = nullptr;
        if (R_SUCCEEDED(nacpGetLanguageEntry(&data->nacp, &entry)) && entry) {
            game.title = text(entry->name, sizeof entry->name);
            game.publisher = text(entry->author, sizeof entry->author);
        }
        game.version = text(data->nacp.display_version, sizeof data->nacp.display_version);
    }
    if (game.title.empty()) {
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016lX", id);
        game.title = hex;
    }
    game.here = isHere(id);
    game.seconds = playSeconds(id);
    return game;
}

int64_t playSeconds(uint64_t id) {
    // Kept open: the system closes it with the app.
    static const bool ready = R_SUCCEEDED(pdmqryInitialize());
    PdmPlayStatistics stats{};
    if (!ready || R_FAILED(pdmqryQueryPlayStatisticsByApplicationId(id, false, &stats)))
        return 0;
    return (int64_t)(stats.playtime / 1000000000ull);
}

bool isHere(uint64_t id) {
    const Ns ns;
    bool installed = true;
    // A game on a game card does not count as installed.
    if (!ns.ok || R_FAILED(nsIsAnyApplicationEntityInstalled(id, &installed)) || installed) return true;
    return isInGameCard(id);
}

std::string icon(uint64_t id) {
    const Ns ns;
    auto data = std::make_unique<NsApplicationControlData>();
    const size_t size = ns.ok ? readControl(id, *data) : 0;
    if (size <= sizeof data->nacp) return "";
    return std::string(reinterpret_cast<const char*>(data->icon), size - sizeof data->nacp);
}

bool open(uint64_t id) { return R_SUCCEEDED(appletRequestLaunchApplication(id, nullptr)); }

#else

// Made up, to try the screen on a PC. EQX_SWITCH_GAMES: how many, or "error".
namespace {
const char* const kNames[] = {"Lantern Harbor",
                              "Thistle and Thunder",
                              "Papercraft Galaxy",
                              "Clockwork Canopy",
                              "Bramble Pip",
                              "Kestrel Squadron",
                              "Élan Vital",
                              "The Extraordinarily Long Journey of the Last Lighthouse Keeper: Complete Edition",
                              "星の港",
                              "Моя ферма",
                              "Orrery Knights",
                              "Tidepool Trek"};
}  // namespace

std::optional<std::vector<uint64_t>> list() {
    const char* wanted = std::getenv("EQX_SWITCH_GAMES");
    if (wanted && std::string(wanted) == "error") return std::nullopt;
    std::vector<uint64_t> ids(wanted ? std::atoi(wanted) : std::size(kNames));
    for (size_t i = 0; i < ids.size(); i++) ids[i] = i;
    return ids;
}

Game read(uint64_t id) {
    const size_t round = id / std::size(kNames);
    return {id, kNames[id % std::size(kNames)] + (round ? " " + std::to_string(round + 1) : ""), "Sample Studio",
            "1.0." + std::to_string(id), isHere(id), playSeconds(id)};
}

int64_t playSeconds(uint64_t id) {
    const int64_t made_up[] = {0, 25 * 60, 12 * 60 * 60 + 600, 3 * 60 * 60};
    return made_up[id % std::size(made_up)];
}

bool isHere(uint64_t id) { return id % 5 != 3; }

std::string icon(uint64_t) {
    std::ifstream in("resources/img/moonlight_icon.jpg", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

bool open(uint64_t) { return false; }

#endif

}  // namespace switchgames
