#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <string>
#include <vector>

#include "emu/LaunchLine.hpp"

using namespace emu;

static std::string lineFor(const std::string& file, const std::string& title) {
    const Console* snes = findConsole("snes");
    REQUIRE(snes != nullptr);
    ConsolePaths p = pathsFor(*snes, "sdmc:/equinox");
    RomEntry r{p.roms + "/" + file, file, title};
    return runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "1|snes|shelf|-1|" + file);
}

TEST_CASE("runnerArgs exact line") {
    CHECK(lineFor("Super Mario World (U) [!].smc", "Super Mario World (U) [!]") ==
          "--protocol 1 --rom \"sdmc:/equinox/roms/snes/Super Mario World (U) [!].smc\" "
          "--title \"Super Mario World (U) [!]\" --saves \"sdmc:/equinox/saves/snes\" "
          "--states \"sdmc:/equinox/states/snes\" --return \"sdmc:/switch/Equinox.nro\" "
          "--resume \"1|snes|shelf|-1|Super Mario World (U) [!].smc\"");
}

TEST_CASE("runnerArgs appends cover and video") {
    const Console* snes = findConsole("snes");
    REQUIRE(snes != nullptr);
    ConsolePaths p = pathsFor(*snes);
    RomEntry r{p.roms + "/Chrono Trigger (USA).sfc", "Chrono Trigger (USA).sfc", "Chrono Trigger (USA)"};
    const std::string base = runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "t");
    CHECK(runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "t", "", "") == base);
    CHECK(runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "t",
                     "sdmc:/equinox/covers/snes/Chrono Trigger (USA).png",
                     "sdmc:/equinox/emulators/snes/video.json") ==
          base + " --cover \"sdmc:/equinox/covers/snes/Chrono Trigger (USA).png\""
                 " --video \"sdmc:/equinox/emulators/snes/video.json\"");
    CHECK(runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "t", "", "a\"b.json") ==
          base + " --video \"ab.json\"");
    CHECK(runnerArgs(*snes, p, r, "sdmc:/switch/Equinox.nro", "t", "c\"d.png") ==
          base + " --cover \"cd.png\"");
}

TEST_CASE("launchLine drops cover then video when too long") {
    const Console* snes = findConsole("snes");
    REQUIRE(snes != nullptr);
    ConsolePaths p = pathsFor(*snes);
    const std::string runner = "sdmc:/switch/equinox-snes9x.nro";
    const std::string cover = "sdmc:/equinox/covers/snes/c.png";
    const std::string video = "sdmc:/equinox/emulators/snes/video.json";
    RomEntry shortRom{p.roms + "/a.sfc", "a.sfc", "a"};
    auto line = launchLine(runner, *snes, p, shortRom, "r", "t", cover, video);
    REQUIRE(line);
    CHECK(line->rfind("\"" + runner + "\" --protocol 1", 0) == 0);
    CHECK(line->find("--cover") != std::string::npos);

    // Title and file name repeat in --title, --rom, --resume: pick sizes that only fit
    // without the cover, or without both optional arguments.
    const std::string base = "\"" + runner + "\" " +
                             runnerArgs(*snes, p, RomEntry{p.roms + "/.sfc", ".sfc", ""}, "r", "t");
    const size_t room = kMaxLaunchLine - base.size();
    const std::string withVideo = " --video \"" + video + "\"";
    // The name appears in --rom, --title and the token "t" (not here), so 2 per char.
    std::string name((room - withVideo.size()) / 2, 'x');
    RomEntry mid{p.roms + "/" + name + ".sfc", name + ".sfc", name};
    line = launchLine(runner, *snes, p, mid, "r", "t", cover, video);
    REQUIRE(line);
    CHECK(line->size() <= kMaxLaunchLine);
    CHECK(line->find("--cover") == std::string::npos);
    CHECK(line->find("--video") != std::string::npos);

    name.assign(room, 'x');
    RomEntry huge{p.roms + "/" + name + ".sfc", name + ".sfc", name};
    CHECK_FALSE(launchLine(runner, *snes, p, huge, "r", "t", cover, video));
}

TEST_CASE("runnerArgs sanitizes") {
    std::string l = lineFor("a.sfc", "Bad \"T\"\nitle");
    CHECK(l.find("--title \"Bad Title\"") != std::string::npos);
    CHECK(lineFor("a.sfc", "Pok\xC3\xA9mon d'Or").find("--title \"Pok\xC3\xA9mon d'Or\"") != std::string::npos);
    CHECK(sanitizeArg(std::string("a\"b\x01\x7f" "c")) == "abc");
}

TEST_CASE("returnPath") {
    CHECK(returnPath("sdmc:/switch/Equinox.nro") == "sdmc:/switch/Equinox.nro");
    CHECK(returnPath("sdmc:/switch/apps/Eqx.nro") == "sdmc:/switch/apps/Eqx.nro");
    CHECK(returnPath("sdmc:/switch/X.NRO") == "sdmc:/switch/X.NRO");
    CHECK(returnPath("") == "sdmc:/switch/Equinox.nro");
    CHECK(returnPath("romfs:/x") == "sdmc:/switch/Equinox.nro");
    CHECK(returnPath("sdmc:/switch/Equinox.elf") == "sdmc:/switch/Equinox.nro");
}

TEST_CASE("launch path normalization") {
    CHECK(normalizeLaunchPath("/switch/Equinox/Equinox.nro") == "sdmc:/switch/Equinox/Equinox.nro");
    CHECK(normalizeLaunchPath("sdmc:/switch/Equinox.nro") == "sdmc:/switch/Equinox.nro");
    CHECK(normalizeLaunchPath("") == "");
    CHECK(normalizeLaunchPath("romfs:/x") == "romfs:/x");
    CHECK(returnPath("/switch/apps/Eqx.nro") == "sdmc:/switch/apps/Eqx.nro");
    CHECK(returnPath("/switch/Equinox.elf") == "sdmc:/switch/Equinox.nro");
}

TEST_CASE("return candidates and pick") {
    using V = std::vector<std::string>;
    CHECK(returnCandidates("/switch/apps/Eqx.nro") ==
          V{"sdmc:/switch/apps/Eqx.nro", "sdmc:/switch/Equinox/Equinox.nro", "sdmc:/switch/Equinox.nro"});
    CHECK(returnCandidates("sdmc:/switch/Equinox/Equinox.nro") ==
          V{"sdmc:/switch/Equinox/Equinox.nro", "sdmc:/switch/Equinox.nro"});
    CHECK(returnCandidates("sdmc:/switch/Equinox.nro") ==
          V{"sdmc:/switch/Equinox.nro", "sdmc:/switch/Equinox/Equinox.nro"});
    CHECK(returnCandidates("") == V{"sdmc:/switch/Equinox/Equinox.nro", "sdmc:/switch/Equinox.nro"});
    CHECK(returnCandidates("romfs:/x") == V{"sdmc:/switch/Equinox/Equinox.nro", "sdmc:/switch/Equinox.nro"});

    auto only = [](const std::string& path) {
        return [path](const std::string& p) { return p == path; };
    };
    CHECK(pickReturnPath("/switch/apps/Eqx.nro", only("sdmc:/switch/apps/Eqx.nro")) == "sdmc:/switch/apps/Eqx.nro");
    // argv[0] gone (moved): the README location.
    CHECK(pickReturnPath("/switch/apps/Eqx.nro", only("sdmc:/switch/Equinox/Equinox.nro")) ==
          "sdmc:/switch/Equinox/Equinox.nro");
    CHECK(pickReturnPath("", only("sdmc:/switch/Equinox.nro")) == "sdmc:/switch/Equinox.nro");
    CHECK(!pickReturnPath("/switch/apps/Eqx.nro", [](const std::string&) { return false; }));
}

TEST_CASE("token round trip and rejects") {
    ResumeToken t{"snes", Origin::Favorites, 2, "a b.sfc"};
    auto d = decodeToken(encodeToken(t));
    REQUIRE(d.has_value());
    CHECK(d->console == "snes");
    CHECK(d->origin == Origin::Favorites);
    CHECK(d->filter == 2);
    CHECK(d->romFile == "a b.sfc");
    CHECK(!decodeToken("2|snes|shelf|-1|x.sfc"));
    CHECK(!decodeToken(""));
    CHECK(!decodeToken("1|snes"));
    CHECK(!decodeToken("1|snes|other|-1|x"));
    CHECK(!decodeToken("1|snes|shelf|abc|x"));
    CHECK(!decodeToken("1|snes|shelf|-2|x"));
    CHECK(!decodeToken("1|snes|shelf|1x|x"));
    CHECK(!decodeToken("1|snes|shelf|-1|x|y"));
}

TEST_CASE("resumeArg") {
    const char* a[] = {"Equinox.nro", "--resume", "1|snes|shelf|-1|a b.sfc"};
    CHECK(resumeArg(3, a) == std::string("1|snes|shelf|-1|a b.sfc"));
    const char* b[] = {"Equinox.nro", "--resume"};
    CHECK(!resumeArg(2, b));
    const char* c[] = {"x", "--mac=..", "--appid=1"};
    CHECK(!resumeArg(3, c));
    const char* d[] = {"x", "--resume=1|snes|shelf|-1|a"};
    CHECK(!resumeArg(2, d));
    const char* e[] = {"x", "--resume", "1|snes|shelf|-1|a", "b", "c.sfc", "--mac=1"};
    CHECK(resumeArg(6, e) == std::string("1|snes|shelf|-1|a b c.sfc"));
}

TEST_CASE("the runner's played time comes after the token and does not join it") {
    const char* a[] = {"Equinox.nro", "--resume", "1|snes|shelf|-1|a b.sfc", "--played", "2700"};
    CHECK(resumeArg(5, a) == std::string("1|snes|shelf|-1|a b.sfc"));
    CHECK(resumeArg(5, a, kPlayedFlag) == std::string("2700"));
    CHECK(!resumeArg(5, a, kPlayFlag)); // "--played" is not "--play"
    const char* older[] = {"Equinox.nro", "--resume", "1|snes|shelf|-1|a.sfc"};
    CHECK(!resumeArg(3, older, kPlayedFlag));
}

// As libnx makes argv from the line.
static std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> out;
    std::string arg;
    bool quoted = false, any = false;
    for (char c : line + " ") {
        if (c == '"') {
            quoted = !quoted;
            any = true;
        } else if (c == ' ' && !quoted) {
            if (any) out.push_back(arg);
            arg.clear();
            any = false;
        } else {
            arg += c;
            any = true;
        }
    }
    return out;
}

TEST_CASE("a shortcut brings the name of the game whole") {
    const Console* snes = findConsole("snes");
    REQUIRE(snes != nullptr);
    for (const std::string file :
         {"a.sfc", "Super Mario World (U) [!].smc", "two  spaces.sfc", "Yoshi's Island.sfc",
          "Pokémon ação.sfc", "マリオ ２.sfc",
          "USA/RPG/Chrono Trigger.sfc", "x --resume y --play z.sfc", "100% & more; #1.sfc"}) {
        CAPTURE(file);
        const auto args = split("\"sdmc:/my apps/Equinox.nro\" " + shortcutArgs(*snes, RomEntry{"", file, ""}));
        std::vector<const char*> argv;
        for (const std::string& arg : args) argv.push_back(arg.c_str());
        CHECK(args[0] == "sdmc:/my apps/Equinox.nro");
        CHECK(!resumeArg((int)argv.size(), argv.data()));
        const auto value = resumeArg((int)argv.size(), argv.data(), kPlayFlag);
        REQUIRE(value);
        const auto token = decodeToken(*value);
        REQUIRE(token);
        CHECK(token->console == "snes");
        CHECK(token->romFile == file);
    }
}
