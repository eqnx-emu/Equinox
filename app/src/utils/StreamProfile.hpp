#pragma once

#include "Host.hpp"

#include <jansson.h>

#include <algorithm>
#include <optional>

// Settings used to hold a second resolution and bitrate for handheld mode.
// Merges them into the only ones left, once per settings file: with the profile
// on, the larger of each stays, and a Native resolution becomes 1080p; with it
// off, nothing changes. A file without the old switch had it on on the Switch
// only. True when `settings` changed and has to be saved.
inline bool merge_stream_profiles(json_t* settings, bool is_switch) {
    if (json_object_get(settings, "single_profile"))
        return false;

    auto number = [settings](const char* key, int fallback) {
        const json_t* value = json_object_get(settings, key);
        return json_is_integer(value) ? (int)json_integer_value(value) : fallback;
    };
    const json_t* separate = json_object_get(settings, "mode_profiles");
    if (separate ? json_is_true(separate) : is_switch) {
        // The fallbacks are the defaults of the versions with two profiles.
        const int docked = number("resolution", 720);
        const int resolution =
            std::max(docked == -1 ? 1080 : docked, number("handheld_resolution", 720));
        const int bitrate = std::max(number("bitrate", 10000), number("handheld_bitrate", 10000));
        json_object_set_new(settings, "resolution", json_integer(resolution));
        json_object_set_new(settings, "bitrate", json_integer(bitrate));
    }
    for (const char* key : {"mode_profiles", "handheld_resolution", "handheld_bitrate"})
        json_object_del(settings, key);
    json_object_set_new(settings, "single_profile", json_true());
    return true;
}

// A PC's own choice in settings.json: "stream": {"resolution", "fps",
// "bitrate"} in its entry of "hosts". A key that Moonlight-Switch does not
// read, so the file stays shared.
inline std::optional<StreamChoice> stream_choice_from_json(const json_t* json) {
    const json_t* resolution = json_object_get(json, "resolution");
    const json_t* fps = json_object_get(json, "fps");
    const json_t* bitrate = json_object_get(json, "bitrate");
    if (!json_is_integer(resolution) || !json_is_integer(fps) || !json_is_integer(bitrate))
        return std::nullopt;
    const StreamChoice choice{(int)json_integer_value(resolution), (int)json_integer_value(fps),
                              (int)json_integer_value(bitrate)};
    if ((choice.resolution != -1 && choice.resolution <= 0) || choice.fps <= 0 || choice.bitrate <= 0)
        return std::nullopt;
    return choice;
}

inline json_t* stream_choice_json(const StreamChoice& choice) {
    json_t* json = json_object();
    json_object_set_new(json, "resolution", json_integer(choice.resolution));
    json_object_set_new(json, "fps", json_integer(choice.fps));
    json_object_set_new(json, "bitrate", json_integer(choice.bitrate));
    return json;
}
