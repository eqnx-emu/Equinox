#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "HttpDownload.hpp"
#include "LibraryFiles.hpp"
#include "LibraryFilesFetch.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <system_error>

using namespace library::files;
namespace fs = std::filesystem;

namespace {

const uint64_t kBase = 0x0100ABC000000000ull;
const std::string kIndex = "https://files.example.invalid/shop/index.json";

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

}  // namespace

TEST_CASE("the kind and base of a TitleID by its low 12 bits") {
    CHECK(kindOf(kBase) == Kind::Base);
    CHECK(baseOf(kBase) == kBase);
    CHECK(kindOf(kBase | 0x800) == Kind::Update);
    CHECK(baseOf(kBase | 0x800) == kBase);
    CHECK(kindOf((kBase ^ 0x1000) | 0x1) == Kind::Dlc);
    CHECK(baseOf((kBase ^ 0x1000) | 0x1) == kBase);
    CHECK(baseOf((kBase ^ 0x1000) | 0x7FF) == kBase);
    CHECK(kindOf(kBase | 0x801) == Kind::Unknown);
    CHECK(baseOf(kBase | 0x801) == 0);
}

TEST_CASE("a TitleID is 16 hex digits") {
    uint64_t id = 0;
    CHECK(parseTitleId("0100abc000000000", id));
    CHECK(id == kBase);
    CHECK(parseTitleId("0100ABC000000800", id));
    CHECK_FALSE(parseTitleId("0100ABC00000080", id));
    CHECK_FALSE(parseTitleId("0100ABC00000080G", id));
    CHECK_FALSE(parseTitleId("0100ABC0000008001", id));
}

TEST_CASE("the file's name gives its TitleID, version and kind") {
    NameInfo info;
    REQUIRE(parseName("Some Game [0100ABC000000000][v65536].nsp", info));
    CHECK(info.titleId == kBase);
    CHECK(info.version == 65536);
    CHECK_FALSE(info.nsz);

    REQUIRE(parseName("Some Game [0100abc000000800] [V131072].NSZ", info));
    CHECK(info.titleId == (kBase | 0x800));
    CHECK(info.version == 131072);
    CHECK(info.nsz);

    REQUIRE(parseName("Plain [0100ABC000000000].nsp", info));
    CHECK(info.version == 0);

    CHECK_FALSE(parseName("No title id [v1].nsp", info));
    CHECK_FALSE(parseName("[0100ABC000000000].xci", info));
    CHECK_FALSE(parseName("[0100ABC000000000].nsp.part", info));
    CHECK_FALSE(parseName("Broken [0100ABC000000000.nsp", info));
}

TEST_CASE("the name of a file is its last segment, percent-decoded") {
    CHECK(fileNameOf("https://h.example.invalid/a%20b/Some%20Game%20%5BX%5D.nsp?token=1#x") ==
          "Some Game [X].nsp");
    CHECK(fileNameOf("https://h.example.invalid/game.nsp") == "game.nsp");
}

TEST_CASE("addresses resolve against the index and stay http or https") {
    std::string out;
    REQUIRE(resolveUrl(kIndex, "https://cdn.example.invalid/g.nsp", out));
    CHECK(out == "https://cdn.example.invalid/g.nsp");
    REQUIRE(resolveUrl(kIndex, "games/Some Game.nsp", out));
    CHECK(out == "https://files.example.invalid/shop/games/Some%20Game.nsp");
    REQUIRE(resolveUrl(kIndex, "/root/g.nsp", out));
    CHECK(out == "https://files.example.invalid/root/g.nsp");
    CHECK_FALSE(resolveUrl(kIndex, "ftp://files.example.invalid/g.nsp", out));
    CHECK_FALSE(resolveUrl(kIndex, "file:///sdmc/g.nsp", out));
    CHECK_FALSE(resolveUrl(kIndex, "games/bad\nname.nsp", out));
    CHECK_FALSE(resolveUrl(kIndex, "games/" + std::string(3000, 'a') + ".nsp", out));
}

TEST_CASE("a host key is scheme and host, with no user, path or port default") {
    CHECK(hostOf("https://u:p@files.example.invalid:8443/shop/g.nsp") == "https://files.example.invalid:8443");
    CHECK(hostOf("http://files.example.invalid/x") == "http://files.example.invalid");
    CHECK(hostOf("games/x.nsp") == "");
}

TEST_CASE("user and password never show") {
    CHECK(redact("https://user:pa55@files.example.invalid/shop/index.json") ==
          "https://files.example.invalid/shop/index.json");
    CHECK(redact("https://files.example.invalid/shop/index.json") ==
          "https://files.example.invalid/shop/index.json");
    // An "@" in the path is not a user.
    CHECK(redact("https://files.example.invalid/a@b.nsp") == "https://files.example.invalid/a@b.nsp");
}

TEST_CASE("an index lists files; the ones that cannot match a game are left out") {
    const std::string json = R"({
        "success": "shop",
        "files": [
            {"url": "https://u:p@cdn.example.invalid/Base [0100ABC000000000][v0].nsp", "size": 100},
            {"url": "Upd [0100ABC000000800][v65536].nsz", "size": 200},
            {"url": "Dlc [0100ABC000001001][v0].nsp", "size": 300},
            {"url": "Unknown [0100ABC000000C00][v0].nsp", "size": 400},
            {"url": "No size [0100ABC000000000][v0].nsp"},
            {"url": "Not a package [0100ABC000000000].xci", "size": 500},
            {"url": "No id.nsp", "size": 600}
        ],
        "directories": ["more/index.json", "ftp://bad.example.invalid/x.json"]
    })";
    Parsed parsed;
    REQUIRE(parseIndex(json, kIndex, parsed));
    REQUIRE(parsed.files.size() == 3);
    CHECK(parsed.skipped == 4);
    CHECK_FALSE(parsed.truncated);

    CHECK(parsed.files[0].base == kBase);
    CHECK(parsed.files[0].kind == Kind::Base);
    CHECK(parsed.files[0].url == "https://u:p@cdn.example.invalid/Base%20[0100ABC000000000][v0].nsp");
    CHECK(parsed.files[0].index == kIndex);  // the index's address, with no user
    CHECK(parsed.files[0].size == 100);

    CHECK(parsed.files[1].kind == Kind::Update);
    CHECK(parsed.files[1].base == kBase);
    CHECK(parsed.files[1].version == 65536);
    CHECK(parsed.files[1].nsz);
    CHECK(parsed.files[1].url == "https://files.example.invalid/shop/Upd%20[0100ABC000000800][v65536].nsz");

    CHECK(parsed.files[2].kind == Kind::Dlc);
    CHECK(parsed.files[2].base == kBase);

    REQUIRE(parsed.directories.size() == 1);
    CHECK(parsed.directories[0] == "https://files.example.invalid/shop/more/index.json");
}

TEST_CASE("a file with no title id in its name is left out whole") {
    Parsed parsed;
    REQUIRE(parseIndex(R"({"files":[{"url":"x [0100ABC000000000].nsp","size":1}]})", kIndex, parsed));
    CHECK(parsed.files.size() == 1);
}

TEST_CASE("an index with only directories is read, with no files") {
    Parsed parsed;
    REQUIRE(parseIndex(R"({"success":"Open NX Shops status list","directories":["https://files.example.invalid/shop/more/index.json","other/index.json"]})",
                       kIndex, parsed));
    CHECK(parsed.files.empty());
    CHECK(parsed.skipped == 0);
    CHECK_FALSE(parsed.truncated);
    REQUIRE(parsed.directories.size() == 2);
    CHECK(parsed.directories[0] == "https://files.example.invalid/shop/more/index.json");
    CHECK(parsed.directories[1] == "https://files.example.invalid/shop/other/index.json");
}

TEST_CASE("an empty files list with no directories is an empty index") {
    Parsed parsed;
    REQUIRE(parseIndex(R"({"files":[]})", kIndex, parsed));
    CHECK(parsed.files.empty());
    CHECK(parsed.directories.empty());
}

TEST_CASE("text that is not an index is refused") {
    Parsed parsed;
    CHECK_FALSE(parseIndex("not json", kIndex, parsed));
    CHECK_FALSE(parseIndex("[]", kIndex, parsed));
    CHECK_FALSE(parseIndex(R"({"success":"no list"})", kIndex, parsed));
    CHECK_FALSE(parseIndex("{}", kIndex, parsed));
    CHECK_FALSE(parseIndex(R"({"directories":"not a list"})", kIndex, parsed));
    CHECK_FALSE(parseIndex(R"({"files":"not a list","directories":["more/index.json"]})", kIndex, parsed));
}

TEST_CASE("the sample index in tools parses") {
    const std::string path = std::string(MOONLIGHT_ROOT) + "/tools/library-index/sample/index.json";
    REQUIRE(fs::exists(path));
    Parsed parsed;
    REQUIRE(parseIndex(slurp(path), "http://127.0.0.1:8000/index.json", parsed));
    CHECK(parsed.files.size() >= 2);
    CHECK(parsed.skipped == 0);
    CHECK(parsed.files[0].url.rfind("http://127.0.0.1:8000/", 0) == 0);
}

TEST_CASE("files match the game they belong to, newest version first") {
    Parsed parsed;
    REQUIRE(parseIndex(R"({"files":[
        {"url":"a [0100ABC000000000][v0].nsp","size":1},
        {"url":"b [0100ABC000000000][v131072].nsz","size":2},
        {"url":"c [0100ABC000000800][v65536].nsp","size":3},
        {"url":"d [0100ABC000001001][v0].nsp","size":4},
        {"url":"other [0100DEF000000000][v0].nsp","size":5}
    ]})", kIndex, parsed));

    Matches matches;
    matches.add(parsed.files);
    matches.add(parsed.files);  // the same index again: nothing twice
    CHECK(matches.size() == 5);
    CHECK(matches.has(kBase));
    CHECK_FALSE(matches.has(0x0100DEF000000001ull));

    const std::vector<const IndexFile*> of = matches.of(kBase);
    REQUIRE(of.size() == 4);
    CHECK(of[0]->version == 131072);  // newest first
    CHECK(of[0]->name == "b [0100ABC000000000][v131072].nsz");
    CHECK(of[1]->kind == Kind::Update);
    CHECK(of[3]->kind == Kind::Dlc);
    CHECK(matches.of(0x0100000000000999ull).empty());
}

TEST_CASE("the list of addresses and the filter are kept") {
    const std::string file = (fs::temp_directory_path() / "eqx_library_files_sources.json").string();
    std::remove(file.c_str());
    Sources none;
    CHECK_FALSE(loadSources(file, none));

    Sources sources;
    sources.urls = {"https://files.example.invalid/shop/index.json", "http://192.168.0.10:8000/index.json"};
    sources.showAll = true;
    REQUIRE(saveSources(file, sources) == SaveResult::Saved);

    Sources loaded;
    REQUIRE(loadSources(file, loaded));
    CHECK(loaded.urls == sources.urls);
    CHECK(loaded.showAll);

    std::ofstream(file) << R"({"urls":["ftp://no.example.invalid/x.json","https://ok.example.invalid/i.json"]})";
    REQUIRE(loadSources(file, loaded));
    REQUIRE(loaded.urls.size() == 1);
    CHECK(loaded.urls[0] == "https://ok.example.invalid/i.json");
    CHECK_FALSE(loaded.showAll);
    std::remove(file.c_str());
}

TEST_CASE("the range of a read and the cache name") {
    CHECK(rangeHeader(0, 4194304) == "Range: bytes=0-4194303");
    CHECK(rangeHeader(4194304, 4194305) == "Range: bytes=4194304-4194304");
    CHECK(cacheName(kIndex).size() == 16);
    CHECK(cacheName(kIndex) == cacheName(kIndex));
    CHECK(cacheName(kIndex) != cacheName(kIndex + "?"));
}

TEST_CASE("a source id is the same with or without its password, and not the password") {
    const std::string id = library::files::sourceIdOf("https://h.example/a/index.json");
    CHECK(library::files::sourceIdOf("https://u:secret@h.example/a/index.json") == id);
    CHECK(library::files::sourceIdOf("https://u@h.example/a/index.json") == id);
    CHECK(library::files::sourceIdOf("https://h.example/b/index.json") != id);
    CHECK(library::files::sourceIdOf("https://u:secret@h.example/a/index.json").find("secret") == std::string::npos);
}

TEST_CASE("files carry the id of the source they came under; directories: two levels, each address once") {
    using namespace library::files;
    const std::string root = "https://u:secret@h.example/root.json";
    const std::map<std::string, std::string> served = {
        {root, R"({"files":[{"url":"A [0100CAFE00000000][v0].nsp","size":1}],"directories":["https://h.example/d1.json"]})"},
        {"https://h.example/d1.json", R"({"files":[{"url":"B [0100CAFE00001000][v0].nsp","size":2}],"directories":["https://u:secret@h.example/root.json","https://h.example/d2.json"]})"},
        {"https://h.example/d2.json", R"({"files":[{"url":"C [0100CAFE00002000][v0].nsp","size":3}],"directories":["https://h.example/d3.json"]})"},
        {"https://h.example/d3.json", R"({"files":[{"url":"D [0100CAFE00003000][v0].nsp","size":4}],"directories":[]})"},
    };
    int reads = 0;
    const Matches matches = collect({root}, [&](const std::string& url, std::string& json) {
        reads++;
        const auto found = served.find(url);
        if (found == served.end())
            return false;
        json = found->second;
        return true;
    });
    // root, d1 and d2 are read; d3 is one level too deep, and d1 lists root again.
    CHECK(reads == 3);
    CHECK(matches.size() == 3);
    CHECK(matches.has(0x0100CAFE00000000ull));
    CHECK(matches.has(0x0100CAFE00001000ull));
    CHECK(matches.has(0x0100CAFE00002000ull));
    CHECK_FALSE(matches.has(0x0100CAFE00003000ull));
    for (const IndexFile& file : matches.all()) {
        CHECK(file.source == sourceIdOf(root));
        CHECK(file.source.find("secret") == std::string::npos);
    }
}

TEST_CASE("a game of the files is one game, titled by its base file") {
    Parsed parsed;
    REQUIRE(parseIndex(R"({"files":[
        {"url":"Upd [0100ABC000000800][v65536].nsp","size":1},
        {"url":"Base [0100ABC000000000][v0].nsp","size":2},
        {"url":"Dlc [0100ABC000001001][v0].nsz","size":3},
        {"url":"Solo [0100777000000800][v65536].nsp","size":4}
    ]})", kIndex, parsed));
    Matches matches;
    matches.add(parsed.files);

    const auto games = gamesOf(matches);  // by base TitleID
    REQUIRE(games.size() == 2);
    // Without a base file, the first file's name does.
    CHECK(games[0].first == 0x0100777000000000ull);
    CHECK(games[0].second == "Solo [0100777000000800][v65536]");
    // The base game's file gives the title, even when an update is listed first.
    CHECK(games[1].first == 0x0100ABC000000000ull);
    CHECK(games[1].second == "Base [0100ABC000000000][v0]");
}

TEST_CASE("saving the sources again replaces the list on the card") {
    const std::string file = (fs::temp_directory_path() / "eqx_library_files_resave.json").string();
    std::remove(file.c_str());
    Sources first;
    first.urls = {"https://a.example.invalid/index.json", "https://b.example.invalid/index.json"};
    REQUIRE(saveSources(file, first) == SaveResult::Saved);
    // rename does not overwrite on FAT (sdmc:/): the second save must still take.
    Sources second;
    second.urls = {"https://b.example.invalid/index.json"};
    REQUIRE(saveSources(file, second) == SaveResult::Saved);

    Sources loaded;
    REQUIRE(loadSources(file, loaded));
    CHECK(loaded.urls == second.urls);
    CHECK_FALSE(fs::exists(file + ".tmp"));
    std::remove(file.c_str());
}

TEST_CASE("a save that fails before the old list is removed leaves it as it was") {
    const std::string file = (fs::temp_directory_path() / "eqx_library_files_unchanged.json").string();
    const std::string temp = file + ".tmp";
    std::error_code ignored;
    fs::remove(file, ignored);
    fs::remove(temp, ignored);
    Sources before;
    before.urls = {"https://old.example.invalid/index.json"};
    REQUIRE(saveSources(file, before) == SaveResult::Saved);

    // Neither the old list nor the new one can be moved: the old one stays on the card.
    Sources after;
    after.urls = {"https://new.example.invalid/index.json"};
    const FileOps stuck{+[](const char*) { return -1; }, +[](const char*, const char*) { return -1; }};
    CHECK(saveSourcesWith(file, after, stuck) == SaveResult::Unchanged);
    CHECK_FALSE(fs::exists(temp));  // the copy is not kept

    Sources loaded;
    REQUIRE(loadSources(file, loaded));
    CHECK(loaded.urls == before.urls);
    fs::remove(file, ignored);
}

TEST_CASE("a save whose rename fails after the old list is removed counts as saved; the next read takes the copy") {
    const std::string file = (fs::temp_directory_path() / "eqx_library_files_pending.json").string();
    const std::string temp = file + ".tmp";
    std::error_code ignored;
    fs::remove(file, ignored);
    fs::remove(temp, ignored);
    Sources before;
    before.urls = {"https://old.example.invalid/index.json"};
    REQUIRE(saveSources(file, before) == SaveResult::Saved);

    // The old list is removed, then the new one cannot be renamed into its place (as on FAT32).
    Sources after;
    after.urls = {"https://new.example.invalid/index.json"};
    after.showAll = true;
    const FileOps noRename{+[](const char* path) { return std::remove(path); },
                           +[](const char*, const char*) { return -1; }};
    CHECK(saveSourcesWith(file, after, noRename) == SaveResult::Pending);
    CHECK_FALSE(fs::exists(file));  // the old list is gone from the card
    CHECK(fs::exists(temp));        // the new one waits in the copy

    // The next read takes the copy and finishes the rename.
    Sources loaded;
    REQUIRE(loadSources(file, loaded));
    CHECK(loaded.urls == after.urls);
    CHECK(loaded.showAll);
    CHECK(fs::exists(file));
    CHECK_FALSE(fs::exists(temp));
    fs::remove(file, ignored);
}

// The app's HTTP call is replaced here: the test says whether the address answers, and with what.
namespace {

struct FakeAddress {
    bool answers = false;
    std::string body;
    int asked = 0;
} gAddress;

void setAddress(bool answers, const std::string& body) {
    gAddress.answers = answers;
    gAddress.body = body;
    gAddress.asked = 0;
}

fs::path freshFolder(const std::string& name) {
    const fs::path dir = fs::temp_directory_path() / ("eqnx-index-cache-" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

}  // namespace

bool httpGetToString(const std::string&, std::string& out, long, const Progress&, std::string& error,
                     long& httpStatus) {
    gAddress.asked++;
    if (!gAddress.answers) {
        httpStatus = 0;
        error = "offline";
        return false;
    }
    httpStatus = 200;
    out = gAddress.body;
    return true;
}

TEST_CASE("Atualizar reads an index from its address, and the copy kept is that read") {
    const std::string folder = freshFolder("read").string();
    REQUIRE(writeIndexCache(folder, kIndex, "old"));
    setAddress(true, "new");
    std::string json;
    bool fresh = false;
    REQUIRE(loadIndex(folder, kIndex, true, nullptr, json, &fresh));
    CHECK(json == "new");
    CHECK(fresh);
    CHECK(gAddress.asked == 1);
    std::string kept;
    REQUIRE(readIndexCache(folder, kIndex, kept));
    CHECK(kept == "new");
}

TEST_CASE("when the address does not answer, the last good copy is shown and is not a read") {
    const std::string folder = freshFolder("offline").string();
    REQUIRE(writeIndexCache(folder, kIndex, "old"));
    setAddress(false, "");
    std::string json;
    bool fresh = true;
    REQUIRE(loadIndex(folder, kIndex, true, nullptr, json, &fresh));
    CHECK(json == "old");
    CHECK_FALSE(fresh);
    CHECK(gAddress.asked == 1);
}

TEST_CASE("without a fetch the address is not asked and the copy is not a read") {
    const std::string folder = freshFolder("nofetch").string();
    REQUIRE(writeIndexCache(folder, kIndex, "old"));
    setAddress(true, "new");
    std::string json;
    bool fresh = true;
    REQUIRE(loadIndex(folder, kIndex, false, nullptr, json, &fresh));
    CHECK(json == "old");
    CHECK_FALSE(fresh);
    CHECK(gAddress.asked == 0);
}

TEST_CASE("an answer is shown even when the copy cannot be written") {
    const fs::path dir = freshFolder("blocked");
    // The cache folder is a file: the copy cannot be written beside it.
    { std::ofstream(dir / "cache") << "x"; }
    setAddress(true, "new");
    std::string json;
    bool fresh = false;
    REQUIRE(loadIndex(dir.string(), kIndex, true, nullptr, json, &fresh));
    CHECK(json == "new");
    CHECK(fresh);
}
