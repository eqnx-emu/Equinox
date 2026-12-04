#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <filesystem>
#include <fstream>
#include <iterator>

#include "PcGames.hpp"
#include "emu/PathUtf8.hpp"

namespace fs = std::filesystem;

static std::string freshFile(const char* name) {
    const fs::path path = fs::temp_directory_path() / name;
    fs::remove(path);
    return emu::toUtf8(path);
}

static Host pc(const std::string& address, const std::string& mac) {
    Host host;
    host.address = address;
    host.mac = mac;
    return host;
}

TEST_CASE("the games of each PC come back") {
    const std::string path = freshFile("equinox_pc_games.json");
    const Host desk = pc("192.168.0.2", "aa:bb:cc:dd:ee:ff");
    PcGames games(path);
    CHECK(games.get(desk).empty());
    CHECK(games.set(desk, {{"Desktop", 1}, {"Pokémon \"X\"", 2}}));
    CHECK_FALSE(games.set(desk, {{"Desktop", 1}, {"Pokémon \"X\"", 2}}));
    REQUIRE(games.save());

    Host renamed = pc("10.0.0.9", desk.mac);
    renamed.hostname = "Sala";
    const std::vector<App> loaded = PcGames(path).get(renamed);
    REQUIRE(loaded.size() == 2);
    CHECK(loaded[1].name == "Pokémon \"X\"");
    CHECK(loaded[1].app_id == 2);

    CHECK(games.set(desk, {{"Desktop", 1}}));
    REQUIRE(games.save());
    CHECK(PcGames(path).get(desk).size() == 1);
    CHECK(games.forget(desk));
    REQUIRE(games.save());
    CHECK(PcGames(path).get(desk).empty());
}

TEST_CASE("a damaged file is the same as none") {
    const std::string path = freshFile("equinox_pc_games_bad.json");
    const Host desk = pc("192.168.0.2", "aa:bb:cc:dd:ee:ff");
    for (const char* body : {"", "{nope", "[1]", "{\"aa:bb:cc:dd:ee:ff\":7}",
                             "{\"aa:bb:cc:dd:ee:ff\":[3,{\"name\":\"A\"},{\"id\":1}]}"}) {
        std::ofstream(emu::fromUtf8(path), std::ios::binary) << body;
        CHECK(PcGames(path).get(desk).empty());
    }
    PcGames games(path);
    games.set(desk, {{"Desktop", 1}});
    REQUIRE(games.save());
    CHECK(PcGames(path).get(desk).size() == 1);
}

TEST_CASE("the picture of each PC's user is kept until the PC is removed") {
    const std::string path = freshFile("equinox_pc_pictures/pc-games.json");
    fs::remove_all(emu::fromUtf8(path).parent_path());
    const Host desk = pc("192.168.0.2", "aa:bb:cc:dd:ee:ff"), other = pc("192.168.0.3", "");
    const std::string jpeg("\xFF\xD8\xFF\xE0\0 one", 9), png = "\x89PNG two";
    PcGames games(path);
    CHECK(games.picture(desk).empty());
    for (const char* body : {"", "<root status_code=\"404\"/>"})
        CHECK_FALSE(games.setPicture(desk, body));
    CHECK(games.picture(desk).empty());

    CHECK(games.setPicture(desk, jpeg));
    CHECK_FALSE(games.setPicture(desk, jpeg));
    CHECK(games.picture(other).empty());
    CHECK(games.setPicture(other, png));
    CHECK(PcGames(path).picture(pc("10.0.0.9", desk.mac)) == games.picture(desk));
    std::ifstream file(emu::fromUtf8(games.picture(desk)), std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(file), {}) == jpeg);
    file.close();

    const Host edited = pc("192.168.0.4", "");
    games.move(other, edited);
    CHECK(games.picture(other).empty());
    CHECK_FALSE(games.picture(edited).empty());
    games.move(desk, pc("10.0.0.9", desk.mac));
    CHECK_FALSE(games.picture(desk).empty());

    games.forget(desk);
    CHECK(games.picture(desk).empty());
    CHECK_FALSE(games.picture(edited).empty());
}

TEST_CASE("PCs without a MAC do not share games") {
    const std::string path = freshFile("equinox_pc_games_mac.json");
    for (const char* mac : {"", "00:00:00:00:00:00"}) {
        PcGames games(path);
        const Host one = pc("192.168.0.2", mac), two = pc("192.168.0.3", mac);
        games.set(one, {{"One", 1}});
        CHECK(games.get(two).empty());
        games.set(two, {{"Two", 2}});
        CHECK(games.get(one)[0].name == "One");

        const Host edited = pc("192.168.0.4", mac);
        CHECK(games.move(one, edited));
        CHECK(games.get(one).empty());
        CHECK(games.get(edited)[0].name == "One");
    }
}
