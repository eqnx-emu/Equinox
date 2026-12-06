#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "StreamProfile.hpp"

namespace {
struct Settings {
    json_t* json;
    explicit Settings(const char* text) : json(json_loads(text, 0, nullptr)) { REQUIRE(json); }
    ~Settings() { json_decref(json); }
    int number(const char* key) const { return (int)json_integer_value(json_object_get(json, key)); }
    bool has(const char* key) const { return json_object_get(json, key) != nullptr; }
};
}  // namespace

TEST_CASE("profile on: the larger resolution and the larger bitrate stay") {
    Settings s(R"({"resolution":1080,"bitrate":15000,"mode_profiles":true,
                   "handheld_resolution":720,"handheld_bitrate":30000})");
    CHECK(merge_stream_profiles(s.json, true));
    CHECK(s.number("resolution") == 1080);
    CHECK(s.number("bitrate") == 30000);
    CHECK_FALSE(s.has("mode_profiles"));
    CHECK_FALSE(s.has("handheld_resolution"));
    CHECK_FALSE(s.has("handheld_bitrate"));

    Settings lower(R"({"resolution":720,"bitrate":40000,"mode_profiles":true,
                       "handheld_resolution":1080,"handheld_bitrate":10000})");
    CHECK(merge_stream_profiles(lower.json, true));
    CHECK(lower.number("resolution") == 1080);
    CHECK(lower.number("bitrate") == 40000);
}

TEST_CASE("profile on with Native: the main one becomes 1080p, the handheld one never wins") {
    Settings main(R"({"resolution":-1,"bitrate":20000,"mode_profiles":true,
                      "handheld_resolution":720,"handheld_bitrate":10000})");
    CHECK(merge_stream_profiles(main.json, true));
    CHECK(main.number("resolution") == 1080);

    Settings handheld(R"({"resolution":540,"bitrate":20000,"mode_profiles":true,
                          "handheld_resolution":-1,"handheld_bitrate":10000})");
    CHECK(merge_stream_profiles(handheld.json, true));
    CHECK(handheld.number("resolution") == 540);
}

TEST_CASE("profile off: the settings stay, only the old keys go") {
    Settings s(R"({"resolution":-1,"bitrate":8000,"mode_profiles":false,
                   "handheld_resolution":1080,"handheld_bitrate":50000})");
    CHECK(merge_stream_profiles(s.json, true));
    CHECK(s.number("resolution") == -1);
    CHECK(s.number("bitrate") == 8000);
    CHECK_FALSE(s.has("mode_profiles"));
    CHECK_FALSE(s.has("handheld_bitrate"));
}

TEST_CASE("missing key: the profile was on on the Switch and off elsewhere") {
    const char* old = R"({"resolution":540,"bitrate":5000})";
    Settings console(old);
    CHECK(merge_stream_profiles(console.json, true));
    CHECK(console.number("resolution") == 720);  // the old handheld defaults
    CHECK(console.number("bitrate") == 10000);

    Settings desktop(old);
    CHECK(merge_stream_profiles(desktop.json, false));
    CHECK(desktop.number("resolution") == 540);
    CHECK(desktop.number("bitrate") == 5000);
}

TEST_CASE("the second start does not merge again") {
    Settings s(R"({"resolution":-1,"bitrate":10000,"mode_profiles":true})");
    CHECK(merge_stream_profiles(s.json, true));
    // What the user picks afterwards stays, with the old keys gone for good.
    json_object_set_new(s.json, "resolution", json_integer(-1));
    json_object_set_new(s.json, "bitrate", json_integer(5000));
    CHECK_FALSE(merge_stream_profiles(s.json, true));
    CHECK(s.number("resolution") == -1);
    CHECK(s.number("bitrate") == 5000);
}

TEST_CASE("a PC's own stream choice is read back as written") {
    json_t* json = stream_choice_json({720, 40, 12000});
    const auto read = stream_choice_from_json(json);
    json_decref(json);
    REQUIRE(read);
    CHECK(read->resolution == 720);
    CHECK(read->fps == 40);
    CHECK(read->bitrate == 12000);
}

TEST_CASE("a PC without a whole stream choice has none") {
    CHECK_FALSE(stream_choice_from_json(nullptr));  // Moonlight-Switch hosts
    Settings partial(R"({"resolution":720,"fps":60})");
    CHECK_FALSE(stream_choice_from_json(partial.json));
    Settings wrong(R"({"resolution":"720","fps":60,"bitrate":10000})");
    CHECK_FALSE(stream_choice_from_json(wrong.json));
    Settings zero(R"({"resolution":720,"fps":0,"bitrate":10000})");
    CHECK_FALSE(stream_choice_from_json(zero.json));
    Settings negative(R"({"resolution":-2,"fps":60,"bitrate":-1})");
    CHECK_FALSE(stream_choice_from_json(negative.json));
    Settings native(R"({"resolution":-1,"fps":60,"bitrate":10000})");
    REQUIRE(stream_choice_from_json(native.json));
    CHECK(stream_choice_from_json(native.json)->resolution == -1);
}
