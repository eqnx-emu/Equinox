#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <zlib.h>

#include <cstring>
#include <string>
#include <vector>

#include "SwitchGames.hpp"

namespace {
constexpr size_t kEntry = 0x300, kFormat = 0x3215;

// As firmware 21 stores it: 32 names, deflated, after their size.
std::vector<uint8_t> packed(size_t slot, const std::string& name) {
    std::vector<uint8_t> titles(kEntry * 32);
    std::memcpy(&titles[slot * kEntry], name.data(), name.size());
    std::vector<uint8_t> nacp(switchgames::kNacpSize, 0xEE);
    z_stream stream{};
    REQUIRE(deflateInit2(&stream, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    stream.next_in = titles.data();
    stream.avail_in = static_cast<uInt>(titles.size());
    stream.next_out = nacp.data() + 2;
    stream.avail_out = kEntry * 16 - 2;
    REQUIRE(deflate(&stream, Z_FINISH) == Z_STREAM_END);
    const uint16_t size = static_cast<uint16_t>(stream.total_out);
    deflateEnd(&stream);
    std::memcpy(nacp.data(), &size, sizeof size);
    nacp[kFormat] = 1;
    return nacp;
}

std::string nameAt(const std::vector<uint8_t>& nacp, size_t slot) {
    return reinterpret_cast<const char*>(&nacp[slot * kEntry]);
}
}  // namespace

TEST_CASE("compressed names go back to their slots") {
    auto nacp = packed(3, "Lantern Harbor");
    switchgames::expandTitles(nacp.data());
    CHECK(nameAt(nacp, 0).empty());
    CHECK(nameAt(nacp, 3) == "Lantern Harbor");
    CHECK(nacp[kFormat] == 0);
    CHECK(nacp[kEntry * 16] == 0xEE);
}

TEST_CASE("a name only in a newer slot is still shown") {
    auto nacp = packed(17, "Moja farma");
    switchgames::expandTitles(nacp.data());
    CHECK(nameAt(nacp, 0) == "Moja farma");
}

TEST_CASE("plain and damaged data stay as they are") {
    std::vector<uint8_t> plain(switchgames::kNacpSize, 0);
    std::memcpy(plain.data(), "Plain", 5);
    auto same = plain;
    switchgames::expandTitles(same.data());
    CHECK(same == plain);

    auto damaged = packed(0, "Lost");
    std::memset(damaged.data() + 2, 0xFF, 8);
    same = damaged;
    switchgames::expandTitles(same.data());
    CHECK(same == damaged);

    damaged[0] = damaged[1] = 0xFF; // longer than the place it is in
    same = damaged;
    switchgames::expandTitles(same.data());
    CHECK(same == damaged);
}
