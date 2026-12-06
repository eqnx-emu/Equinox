#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "emu/LibraryIndex.hpp"
#include "emu/PathUtf8.hpp"

namespace fs = std::filesystem;

static emu::ConsolePaths tempPaths(const char* name) {
    fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    fs::create_directories(dir / "roms");
    emu::ConsolePaths paths;
    paths.emulator = emu::toUtf8(dir);
    paths.roms = emu::toUtf8(dir / "roms");
    return paths;
}

static void touch(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << body;
}

TEST_CASE("the index brings back everything the list knows") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_round");
    emu::LibraryGame game;
    game.rom = emu::romEntryFor(paths.roms, "Jogo (U).7z");
    game.hasCover = true;
    game.snapPath = "sdmc:/snap.png";
    game.titlePath = "sdmc:/title.png";
    game.hasData = true;
    game.meta.size = 1234;
    game.meta.mtime = 99;
    game.meta.identified = true;
    game.meta.crc = 0xABCD1234;
    game.meta.canonical = "Jogo (USA)";
    game.meta.snap = emu::PartState::Ok;
    game.meta.synopsisText = "Texto";
    emu::LibraryGame bare;
    bare.rom = emu::romEntryFor(paths.roms, "Outro.sfc");
    bare.missed = true;

    REQUIRE(emu::saveLibraryIndex(paths, "1.0", {game, bare}));
    std::vector<emu::LibraryGame> loaded;
    REQUIRE(emu::loadLibraryIndex(paths, "1.0", loaded));
    REQUIRE(loaded.size() == 2);
    CHECK(loaded[0].rom.path == paths.roms + "/Jogo (U).7z");
    CHECK(loaded[0].rom.title == "Jogo (U)");
    CHECK(loaded[0].hasCover);
    CHECK_FALSE(loaded[0].missed);
    CHECK(loaded[0].snapPath == "sdmc:/snap.png");
    CHECK(loaded[0].titlePath == "sdmc:/title.png");
    CHECK(loaded[0].hasData);
    CHECK(loaded[0].meta.size == 1234);
    CHECK(loaded[0].meta.mtime == 99);
    CHECK(loaded[0].meta.identified);
    CHECK(loaded[0].meta.crc == 0xABCD1234);
    CHECK(loaded[0].meta.canonical == "Jogo (USA)");
    CHECK(loaded[0].meta.snap == emu::PartState::Ok);
    CHECK(loaded[0].meta.synopsisText == "Texto");
    CHECK(loaded[1].missed);
    CHECK_FALSE(loaded[1].hasData);
}

TEST_CASE("an index that cannot be trusted is not used") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_bad");
    std::vector<emu::LibraryGame> loaded;
    CHECK_FALSE(emu::loadLibraryIndex(paths, "1.0", loaded));

    emu::LibraryGame game;
    game.rom = emu::romEntryFor(paths.roms, "Jogo.sfc");
    REQUIRE(emu::saveLibraryIndex(paths, "1.0", {game}));
    touch(emu::fromUtf8(emu::libraryIndexPath(paths)), "{nope");
    CHECK_FALSE(emu::loadLibraryIndex(paths, "1.0", loaded));

    REQUIRE(emu::saveLibraryIndex(paths, "1.0", {}));
    CHECK_FALSE(emu::loadLibraryIndex(paths, "1.0", loaded));
}

TEST_CASE("after an app update the index stays and missed covers are looked for again") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_update");
    std::vector<emu::LibraryGame> games(2);
    games[0].rom = emu::romEntryFor(paths.roms, "Com capa.sfc");
    games[0].hasCover = true;
    games[1].rom = emu::romEntryFor(paths.roms, "Sem capa.sfc");
    games[1].missed = true;
    REQUIRE(emu::saveLibraryIndex(paths, "1.0", games));

    std::vector<emu::LibraryGame> loaded;
    REQUIRE(emu::loadLibraryIndex(paths, "2.0", loaded));
    REQUIRE(loaded.size() == 2);
    CHECK(loaded[0].hasCover);
    CHECK_FALSE(loaded[1].missed);
}

TEST_CASE("the check tells what came and what went") {
    const emu::LibraryDiff diff = emu::diffLibrary({"b.7z", "a.7z", "c.7z"}, {"d.7z", "a.7z", "c.7z"});
    CHECK(diff.added == std::vector<std::string>{"d.7z"});
    CHECK(diff.removed == std::vector<std::string>{"b.7z"});
    const emu::LibraryDiff same = emu::diffLibrary({"a.7z"}, {"a.7z"});
    CHECK(same.added.empty());
    CHECK(same.removed.empty());
}

TEST_CASE("the folder listing gives only names the console accepts") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_list");
    const fs::path roms = emu::fromUtf8(paths.roms);
    touch(roms / "b.7z", "x");
    touch(roms / "a.SFC", "x");
    touch(roms / ".hidden.7z", "x");
    touch(roms / "notes.txt", "x");

    emu::Console console;
    console.extensions = {".sfc", ".7z"};
    std::vector<std::string> names;
    REQUIRE(emu::listRomNames(paths.roms, console, names));
    std::sort(names.begin(), names.end());
    CHECK(names == std::vector<std::string>{"a.SFC", "b.7z"});

    names.clear();
    CHECK_FALSE(emu::listRomNames(paths.roms + "/missing", console, names));
}

TEST_CASE("empty files are not games") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_usable");
    const fs::path roms = emu::fromUtf8(paths.roms);
    touch(roms / "full.7z", "x");
    touch(roms / "empty.7z", "");
    CHECK(emu::romFileUsable(paths.roms + "/full.7z"));
    CHECK_FALSE(emu::romFileUsable(paths.roms + "/empty.7z"));
    CHECK_FALSE(emu::romFileUsable(paths.roms + "/gone.7z"));
}

TEST_CASE("games inside folders are found, with the folder in their file name") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_folders");
    const fs::path roms = emu::fromUtf8(paths.roms);
    touch(roms / "Crash Bandicoot (USA)" / "Crash Bandicoot (USA).cue", "x");
    touch(roms / "Crash Bandicoot (USA)" / "Crash Bandicoot (USA).bin", "x");
    touch(roms / "Tekken 3.chd", "x");
    touch(roms / "a" / "b" / "c" / "Deep.chd", "x");
    touch(roms / "a" / "b" / "c" / "d" / "Too Deep.chd", "x");
    touch(roms / ".hidden" / "Secret.chd", "x");
    touch(roms / "Empty" / "Empty.chd", "");

    emu::Console console;
    console.extensions = {".cue", ".chd", ".m3u"};
    const std::vector<emu::RomEntry> found = emu::scanRoms(paths.roms, console);
    std::vector<std::string> names;
    for (const emu::RomEntry& rom : found) names.push_back(rom.fileName);
    CHECK(names == std::vector<std::string>{"Crash Bandicoot (USA)/Crash Bandicoot (USA).cue",
                                            "a/b/c/Deep.chd", "Tekken 3.chd"});
    CHECK(found[0].title == "Crash Bandicoot (USA)");
    CHECK(found[0].path == paths.roms + "/Crash Bandicoot (USA)/Crash Bandicoot (USA).cue");

    std::vector<std::string> listed;
    REQUIRE(emu::listRomNames(paths.roms, console, listed));
    std::sort(listed.begin(), listed.end());
    CHECK(listed == std::vector<std::string>{"Crash Bandicoot (USA)/Crash Bandicoot (USA).cue",
                                             "Empty/Empty.chd", "Tekken 3.chd", "a/b/c/Deep.chd"});
}

TEST_CASE("the discs an m3u lists show only as the m3u") {
    const emu::ConsolePaths paths = tempPaths("equinox_index_m3u");
    const fs::path roms = emu::fromUtf8(paths.roms);
    const fs::path game = roms / "Final Fantasy VII (USA)";
    touch(game / "Final Fantasy VII (USA).m3u",
          "# discs\r\nFinal Fantasy VII (USA) (Disc 1).chd\r\n.\\Final Fantasy VII (USA) (Disc 2).CHD\r\n");
    touch(game / "Final Fantasy VII (USA) (Disc 1).chd", "x");
    touch(game / "Final Fantasy VII (USA) (Disc 2).chd", "x");
    touch(game / "Final Fantasy VII (USA) (Disc 3).chd", "x");

    emu::Console console;
    console.extensions = {".chd", ".m3u"};
    std::vector<std::string> names;
    for (const emu::RomEntry& rom : emu::scanRoms(paths.roms, console)) names.push_back(rom.fileName);
    CHECK(names == std::vector<std::string>{
                       "Final Fantasy VII (USA)/Final Fantasy VII (USA) (Disc 3).chd",
                       "Final Fantasy VII (USA)/Final Fantasy VII (USA).m3u"});
}

TEST_CASE("file names sort by the game's own name, whatever folder holds it") {
    CHECK(emu::romFileNameLess("Zelda/Alpha.sfc", "Beta.sfc"));
    CHECK(emu::romFileNameLess("beta.sfc", "Gamma/Beta.sfc"));
    CHECK_FALSE(emu::romFileNameLess("Gamma.sfc", "Alpha/Beta.sfc"));
    CHECK(emu::romBaseName("a/b/Game.cue") == "Game.cue");
    CHECK(emu::romBaseName("Game.cue") == "Game.cue");
}

TEST_CASE("covers that arrived while the list was closed are marked from the card") {
    std::vector<emu::LibraryGame> games(4);
    games[0].rom.title = "Tetris";                    // cover came in the background
    games[1].rom.title = "Wario Land";                // still missing
    games[2].rom.title = "Pokemon";
    games[2].hasCover = true;                         // already known
    games[3].rom.title = "Zelda";
    games[3].missed = true;                           // libretro lacked it: never asked again
    const auto onCard = [](const emu::LibraryGame& g) {
        return g.rom.title == "Tetris" || g.rom.title == "Pokemon" || g.rom.title == "Zelda";
    };
    CHECK(emu::markCoversOnCard(games, onCard) == 1);
    CHECK(games[0].hasCover);
    CHECK_FALSE(games[1].hasCover);
    CHECK(games[2].hasCover);
    CHECK_FALSE(games[3].hasCover);
}

TEST_CASE("covered and missed games are not looked up on the card") {
    std::vector<emu::LibraryGame> games(2);
    games[0].hasCover = true;
    games[1].missed = true;
    int lookups = 0;
    CHECK(emu::markCoversOnCard(games, [&](const emu::LibraryGame&) { return ++lookups, true; }) == 0);
    CHECK(lookups == 0);
}
