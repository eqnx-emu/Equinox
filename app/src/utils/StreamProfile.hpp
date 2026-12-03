#pragma once

#include <jansson.h>

#include <algorithm>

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
