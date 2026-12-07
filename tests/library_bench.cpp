// A manual tool: how long a large catalog takes and how much memory it holds.
// It makes its own catalog of made-up games, reads it as the room does and
// prints the times and the memory of the process.
//
//   library_bench <folder> [games=12000] [bytes of each=2700]

#include "LibraryBadge.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryQuery.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

namespace {

struct Memory {
    double now = 0, peak = 0;  // MiB
};

Memory memory() {
    Memory m;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    m.now = counters.WorkingSetSize / 1048576.0;
    m.peak = counters.PeakWorkingSetSize / 1048576.0;
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    m.now = m.peak = usage.ru_maxrss / 1024.0;
#endif
    return m;
}

double ms(const std::function<void()>& work, int times = 1) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < times; i++) work();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / times;
}

void line(const char* what, double took, const char* more = "") {
    const Memory m = memory();
    std::printf("%-46s %9.1f ms   now %7.1f MiB   peak %7.1f MiB  %s\n", what, took, m.now, m.peak, more);
}

std::string hashOf(int n) {
    char hex[41];
    std::snprintf(hex, sizeof(hex), "%040x", n);
    return hex;
}

const char* const kWords[] = {"Amber", "Brass", "Cinder", "Dapple", "Ember", "Fennel", "Gossamer", "Hollow",
                              "Indigo", "Juniper", "Kindle", "Lumen", "Nimbus", "Ochre", "Pewter", "Quill"};
const char* const kNouns[] = {"Atlas", "Bastion", "Caravan", "Drift", "Estuary", "Garden", "Hearth", "Isles",
                              "Junction", "Meridian", "Nocturne", "Outpost", "Passage", "Quarry", "Sextant", "Tides"};

// A made-up game with every field, about `weight` bytes of JSON.
std::string game(int n, size_t weight) {
    const std::string name = std::string(kWords[n % 16]) + " " + kNouns[n / 16 % 16] + " " + std::to_string(n);
    std::string description = name + " is a made-up game of this sample catalog. ";
    while (description.size() + 800 < weight)
        description += "You cross a quiet country by boat and by foot, and mend what the storm broke. ";
    return "{\"title\": \"" + name + "\", \"size\": \"" + std::to_string(1 + n % 60) + "." + std::to_string(n % 10) +
           " GB\", \"year\": " + std::to_string(1998 + n % 29) + ", \"genre\": [\"" + (n % 3 ? "Adventure" : "Puzzle") +
           "\", \"" + (n % 5 ? "Strategy" : "Racing") + "\"], \"developer\": \"Studio " + std::to_string(n % 211) +
           "\", \"publisher\": \"Press " + std::to_string(n % 53) +
           "\", \"interface_lang\": [\"English\", \"Português\", \"Español\"], \"voice_lang\": [\"English\"], "
           "\"performance\": \"30 FPS\", \"cover\": \"http://192.168.1.10/covers/" + std::to_string(n) +
           ".jpg\", \"screenshots\": [\"http://192.168.1.10/shots/" + std::to_string(n) +
           "-1.jpg\", \"http://192.168.1.10/shots/" + std::to_string(n) + "-2.jpg\", \"http://192.168.1.10/shots/" +
           std::to_string(n) + "-3.jpg\"], \"description\": \"" + description + "\", \"title_id\": \"0100" +
           hashOf(n).substr(28) + "\", \"magnet\": \"magnet:?xt=urn:btih:" + hashOf(n + 1) + "&dn=" +
           std::to_string(n) +
           "&tr=http%3A%2F%2F192.168.1.10%3A6969%2Fannounce&tr=udp%3A%2F%2F192.168.1.11%3A6969%2Fannounce\"}";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("library_bench <folder> [games=12000] [bytes of each=2700]\n");
        return 2;
    }
    const fs::path dir = argv[1];
    const int games = argc > 2 ? std::atoi(argv[2]) : 12000;
    const size_t weight = argc > 3 ? static_cast<size_t>(std::atoi(argv[3])) : 2700;
    const std::string address = "http://192.168.1.10:8000/library.json";
    fs::remove_all(dir);
    fs::create_directories(dir / "cache");

    // The catalog as a server would give it, written a game at a time.
    const fs::path served = dir / "served.json";
    {
        std::ofstream out(served, std::ios::binary);
        out << "[\n";
        for (int i = 0; i < games; i++) out << (i ? ",\n" : "") << game(i, weight);
        out << "\n]\n";
    }
    std::printf("catalog: %d games, %.1f MiB (%ju bytes)\n", games, fs::file_size(served) / 1048576.0,
                static_cast<uintmax_t>(fs::file_size(served)));
    line("start", 0);

    library::Store store(dir.generic_string());
    store.setUrl(address);
    const library::Fetch download = [&](const std::string&, const std::string& path) {
        std::error_code ec;
        fs::copy_file(served, path, fs::copy_options::overwrite_existing, ec);
        return ec ? library::Problem::Network : library::Problem::None;
    };

    // The first time: downloaded to the card, read from there, kept.
    library::Loaded loaded;
    line("first load (copy to the card + read)", ms([&] { loaded = store.load(false, download); }));
    if (loaded.problem != library::Problem::None || loaded.catalog.entries.empty()) {
        std::printf("the catalog was not read: problem %d\n", static_cast<int>(loaded.problem));
        return 1;
    }
    std::printf("  entries %zu, ignored %zu\n", loaded.catalog.entries.size(), loaded.catalog.ignored);

    // Opening the room: from the copy, no request.
    loaded = {};
    const library::Fetch none = [](const std::string&, const std::string&) { return library::Problem::Network; };
    line("open from the copy", ms([&] { loaded = store.load(false, none); }));

    // An update: the catalog on the screen stays in memory while the new one is read.
    library::Loaded fresh;
    line("update (old one kept meanwhile)", ms([&] { fresh = store.load(true, download); }));
    loaded = std::move(fresh);
    fresh = {};
    line("after the update", 0);

    const library::Catalog& catalog = loaded.catalog;
    std::unordered_map<std::string, size_t> byId;
    line("index by id", ms([&] {
             byId.clear();
             byId.reserve(catalog.entries.size());
             for (size_t i = 0; i < catalog.entries.size(); i++) byId[catalog.entries[i].id] = i;
         }));

    // What the room does on the UI thread.
    const std::set<uint64_t> installed = {0x0100000000000007ull, 0x0100000000000100ull};
    const library::Space space{64ull * 1000 * 1000 * 1000, true, 20ull * 1000 * 1000 * 1000};
    library::Marked marked;
    line("marks of every game (badge, fits)", ms([&] { marked = library::markAll(catalog, installed, {}, {}, space); }, 20));
    std::vector<library::Mark> marks(catalog.entries.size());
    for (size_t i = 0; i < marks.size(); i++)
        marks[i] = {marked.badges[i] == library::Badge::Installed, marked.fits[i].fit};

    size_t found = 0;
    const auto arrange = [&](const std::string& search, library::Sort sort, bool fitsOnly) {
        found = library::arrange(catalog, marks, {search, sort, fitsOnly}).order.size();
    };
    char more[64];
    for (const char* search : {"meridian", "studio 17", "zzzz", "a"}) {
        const double took = ms([&] { arrange(search, library::Sort::TitleAz, false); }, 20);
        std::snprintf(more, sizeof(more), "%zu found", found);
        line((std::string("search \"") + search + "\"").c_str(), took, more);
    }
    const std::pair<const char*, library::Sort> sorts[] = {
        {"order: title A-Z", library::Sort::TitleAz},      {"order: title Z-A", library::Sort::TitleZa},
        {"order: year", library::Sort::YearNew},           {"order: size", library::Sort::SizeBig},
        {"order: installed", library::Sort::InstalledLast}, {"order: what fits first", library::Sort::FitsFirst}};
    for (const auto& [name, sort] : sorts) line(name, ms([&] { arrange("", sort, false); }, 20));
    line("only what fits + search + order by size", ms([&] { arrange("amber", library::Sort::SizeBig, true); }, 20));

    // The details of the game on the screen, from the file.
    library::Details details;
    size_t read = 0;
    const double each = ms([&] {
        for (size_t i = 0; i < catalog.entries.size(); i += catalog.entries.size() / 500 + 1)
            read += library::readDetails(loaded.file, catalog.entries[i], details) ? 1 : 0;
    });
    std::snprintf(more, sizeof(more), "%zu read, %.3f ms each", read, read ? each / read : 0);
    line("details of 500 games, from the file", each, more);

    // What it would take to keep every field of every game in memory instead.
    std::vector<library::Details> all(catalog.entries.size());
    const Memory before = memory();
    const double took = ms([&] {
        for (size_t i = 0; i < catalog.entries.size(); i++) library::readDetails(loaded.file, catalog.entries[i], all[i]);
    });
    std::snprintf(more, sizeof(more), "+%.1f MiB", memory().now - before.now);
    line("(all the details in memory: not what the app does)", took, more);
    return 0;
}
