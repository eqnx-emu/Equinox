#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <jansson.h>

#include "SwitchFavorites.hpp"

TEST_CASE("an id of 64 bits comes back whole") {
    json_t* saved = switchFavoritesJson({{0xFEDCBA9876543211, "A"}, {0x0100F2C0115B6000, "B \"2\""}});
    const auto read = parseSwitchFavorites(saved);
    json_decref(saved);
    REQUIRE(read.size() == 2);
    CHECK(read[0].id == 0xFEDCBA9876543211);
    CHECK(read[1].id == 0x0100F2C0115B6000);
    CHECK(read[1].title == "B \"2\"");
}

TEST_CASE("bad and repeated entries are skipped") {
    CHECK(parseSwitchFavorites(nullptr).empty());
    json_t* root = json_loads(R"([42, {"title": "no id"}, {"id": 7}, {"id": ""}, {"id": "01xyz"},
        {"id": "11112222333344445"}, {"id": "0100000000000001"}, {"id": "0100000000000001", "title": "again"}])", 0, nullptr);
    REQUIRE(root);
    const auto read = parseSwitchFavorites(root);
    json_decref(root);
    REQUIRE(read.size() == 1);
    CHECK(read[0].title == "0100000000000001");
}
