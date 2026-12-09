#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "emu/CoverName.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/RomScan.hpp"

namespace fs = std::filesystem;

static void put(const fs::path& p, const std::string& body) {
    std::ofstream f(p, std::ios::binary);
    f << body;
}

TEST_CASE("scanRoms filters and sorts") {
    const emu::Console* snes = emu::findConsole("snes");
    REQUIRE(snes != nullptr);
    fs::path dir = fs::temp_directory_path() /
                   ("equinox_roms_" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir / "sub");
    put(dir / "Super Metroid (USA).sfc", "x");
    put(dir / "b.SMC", "x");
    put(dir / "B2.ZIP", "x");
    put(dir / "Super Mario World v1.1.sfc", "x");
    put(dir / emu::fromUtf8("Pok\xC3\xA9mon d'Or.zip"), "x");
    put(dir / "._Super Metroid (USA).sfc", "x");
    put(dir / ".DS_Store", "x");
    put(dir / "notes.txt", "x");
    put(dir / "vazio.sfc", "");
    put(dir / "sub" / "x.sfc", "x");

    auto roms = emu::scanRoms(emu::toUtf8(dir), *snes);
    // The game in a folder is found too, sorted by its own name.
    REQUIRE(roms.size() == 6);
    CHECK(roms[0].fileName == "b.SMC");
    CHECK(roms[0].title == "b");
    CHECK(roms[2].fileName == "Pok\xC3\xA9mon d'Or.zip");
    CHECK(roms[2].title == "Pok\xC3\xA9mon d'Or");
    CHECK(roms[0].title == "b");
    CHECK(roms[1].fileName == "B2.ZIP");
    CHECK(roms[3].title == "Super Mario World v1.1");
    CHECK(roms[4].title == "Super Metroid (USA)");
    CHECK(roms[5].fileName == "sub/x.sfc");
    CHECK(roms[5].title == "x");
    CHECK(fs::exists(emu::fromUtf8(roms[2].path)));

    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("scanRoms lists Mega Drive, Master System and Game Gear games") {
    fs::path dir = fs::temp_directory_path() /
                   ("equinox_sega_" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    for (const char* name : {"Sonic.md", "Streets.GEN", "Shinobi.smd", "Columns.bin", "Alex Kidd.sms",
                             "Sonic GG.gg", "Pack.zip", "Pack.7z", "Track 01.cue", "Doom.sfc"})
        put(dir / name, "x");

    auto names = [&](const char* slug) {
        std::vector<std::string> out;
        for (const auto& rom : emu::scanRoms(emu::toUtf8(dir), *emu::findConsole(slug)))
            out.push_back(rom.fileName);
        std::sort(out.begin(), out.end());
        return out;
    };
    CHECK(names("md") == std::vector<std::string>{"Columns.bin", "Pack.7z", "Pack.zip", "Shinobi.smd",
                                                  "Sonic.md", "Streets.GEN"});
    CHECK(names("sms") == std::vector<std::string>{"Alex Kidd.sms", "Pack.7z", "Pack.zip"});
    CHECK(names("gg") == std::vector<std::string>{"Pack.7z", "Pack.zip", "Sonic GG.gg"});
    // A .bin is a Mega Drive game; PlayStation only lists the .cue.
    CHECK(names("ps1") == std::vector<std::string>{"Track 01.cue"});

    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("scanRoms missing dir") {
    const emu::Console* snes = emu::findConsole("snes");
    CHECK(emu::scanRoms("/definitely/not/here/equinox", *snes).empty());
}

TEST_CASE("cover candidates") {
    CHECK(emu::coverNameCandidates("Super Mario World (U) [!]") ==
          std::vector<std::string>{"Super Mario World (U) [!]", "Super Mario World (U)",
                                   "Super Mario World (USA)", "Super Mario World"});
    // libretro always names the region: a plain name gets the common ones.
    CHECK(emu::coverNameCandidates("Super Metroid") ==
          std::vector<std::string>{"Super Metroid", "Super Metroid (USA)",
                                   "Super Metroid (USA, Europe)", "Super Metroid (World)",
                                   "Super Metroid (Europe)", "Super Metroid (Japan)"});
    CHECK(emu::coverNameCandidates("Star Fox: Assault?")[0] == "Star Fox_ Assault_");
    CHECK(emu::coverNameCandidates("Star Fox: Assault?")[1] == "Star Fox_ Assault_ (USA)");
    CHECK(emu::coverNameCandidates("a&b*c/d:e`f<g>h?i\\j|k\"l")[0] ==
          "a_b_c_d_e_f_g_h_i_j_k_l");
    // A title that already names its region gets no guessed ones.
    CHECK(emu::coverNameCandidates("Super Mario World (USA)") ==
          std::vector<std::string>{"Super Mario World (USA)", "Super Mario World"});
}

TEST_CASE("cover url and path") {
    const emu::Console* snes = emu::findConsole("snes");
    CHECK(emu::coverUrl(*snes, "Super Metroid (Japan, USA) (En,Ja)") ==
          "https://thumbnails.libretro.com/Nintendo%20-%20Super%20Nintendo%20Entertainment%20System/"
          "Named_Boxarts/Super%20Metroid%20%28Japan%2C%20USA%29%20%28En%2CJa%29.png");
    CHECK(emu::coverUrl(*snes, "Pok\xC3\xA9").find("Pok%C3%A9.png") != std::string::npos);
    CHECK(emu::coverPath(emu::pathsFor(*snes, "sdmc:/equinox"), "Zelda") == "sdmc:/equinox/covers/snes/Zelda.png");
}

TEST_CASE("thumb urls, paths and name candidates") {
    const emu::Console* snes = emu::findConsole("snes");
    REQUIRE(snes);
    const std::string base =
        "https://thumbnails.libretro.com/Nintendo%20-%20Super%20Nintendo%20Entertainment%20System/";
    CHECK(emu::thumbUrl(*snes, emu::ThumbKind::Snap, "Super Mario World (USA)") ==
          base + "Named_Snaps/Super%20Mario%20World%20%28USA%29.png");
    CHECK(emu::thumbUrl(*snes, emu::ThumbKind::Title, "Super Mario World (USA)") ==
          base + "Named_Titles/Super%20Mario%20World%20%28USA%29.png");
    const auto p = emu::pathsFor(*snes);
    CHECK(emu::thumbPath(p, emu::ThumbKind::Title, "x") == p.titles + "/x.png");
    CHECK(emu::thumbPath(p, emu::ThumbKind::Snap, "x") == p.snaps + "/x.png");
    CHECK(emu::thumbPath(p, emu::ThumbKind::Boxart, "x") == p.covers + "/x.png");

    const std::string canon = "Legend of Zelda, The - A Link to the Past (USA)";
    CHECK(emu::thumbNameCandidates(canon, "zelda")[0] == canon);
    CHECK(emu::thumbNameCandidates("", "zelda") == emu::coverNameCandidates("zelda"));
    CHECK(emu::thumbNameCandidates("A/B (USA)", "zelda")[0] == "A_B (USA)");
    const auto dup = emu::thumbNameCandidates("zelda", "zelda");
    CHECK(dup[0] == "zelda");
    CHECK(std::count(dup.begin(), dup.end(), "zelda") == 1);
}

TEST_CASE("the game count is remembered per console folder") {
    fs::path dir = fs::temp_directory_path() /
                   ("equinox_count_" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    emu::ConsolePaths paths;
    paths.emulator = emu::toUtf8(dir);
    CHECK(emu::readRomCount(paths) == -1);
    emu::writeRomCount(paths, 1234);
    CHECK(emu::readRomCount(paths) == 1234);
    emu::writeRomCount(paths, 0);
    CHECK(emu::readRomCount(paths) == 0);
}
