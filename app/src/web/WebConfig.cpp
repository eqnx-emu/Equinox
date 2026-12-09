//
//  WebConfig.cpp
//  Equinox
//

#include "WebConfig.hpp"

#include "SeedingPrefs.hpp"

#include <jansson.h>

#include <memory>

namespace web::config {

namespace {

Field toggle(const std::string& key, const std::string& group, Takes takes = Takes::NextStream) {
    Field f;
    f.key = key;
    f.group = group;
    f.kind = Kind::Bool;
    f.takes = takes;
    return f;
}

Field choice(const std::string& key, const std::string& group, std::vector<int> choices,
             Takes takes = Takes::NextStream) {
    Field f = toggle(key, group, takes);
    f.kind = Kind::Choice;
    f.choices = std::move(choices);
    return f;
}

Field range(const std::string& key, const std::string& group, int min, int max, Takes takes = Takes::NextStream) {
    Field f = toggle(key, group, takes);
    f.kind = Kind::Int;
    f.min = min;
    f.max = max;
    return f;
}

Field text(const std::string& key, const std::string& group, Kind kind, size_t length) {
    Field f = toggle(key, group, Takes::Now);
    f.kind = kind;
    f.maxLength = length;
    return f;
}

std::vector<int> upTo(int count) {
    std::vector<int> values;
    for (int i = 0; i < count; i++)
        values.push_back(i);
    return values;
}

}  // namespace

std::vector<Field> fields(const Limits& limits) {
    std::vector<Field> all;
    // Video
    all.push_back(choice("fps", "video", {30, 40, 60, 120}));
    all.push_back(choice("resolution", "video", {-1, 360, 480, 540, 720, 1080, 1440}));
    all.push_back(choice("scale", "video", {50, 75, 100, 200}));
    all.push_back(range("bitrate", "video", 500, limits.maxKbps));
    all.push_back(choice("frame_pacing", "video", {1, 2, 3}));
    all.push_back(choice("virtual_display", "video", {0, 1, 2}));
    all.push_back(choice("codec", "video", {0, 1}));
    if (limits.console)
        all.push_back(toggle("decoder_clock", "video"));
    all.push_back(toggle("sops", "video"));
    // Controls
    all.push_back(toggle("swap", "controls"));
    all.push_back(choice("layout", "controls", upTo(limits.layouts)));
    all.push_back(choice("overlay_time", "controls", upTo(6)));
    all.push_back(choice("mouse_time", "controls", upTo(6)));
    if (limits.console) {
        all.push_back(choice("guide_system", "controls", {0, 1, 2}));
        all.push_back(choice("overlay_system", "controls", {0, 1, 2}));
    }
    all.push_back(range("rumble", "controls", 0, 100));
    all.push_back(toggle("dpad", "controls"));
    all.push_back(range("stick_left", "controls", 0, 99));
    all.push_back(range("stick_right", "controls", 0, 99));
    // Audio
    all.push_back(toggle("pc_audio", "audio"));
    all.push_back(toggle("amplify", "audio"));
    // Input
    all.push_back(choice("keyboard", "input", {0, 1}));
    all.push_back(choice("fingers", "input", {3, 4, 5, -1}));
    all.push_back(toggle("touch", "input"));
    all.push_back(toggle("mouse_keys", "input"));
    all.push_back(toggle("mouse_scroll", "input"));
    all.push_back(range("mouse_speed", "input", 0, 100));
    // Screen
    all.push_back(toggle("metrics", "screen"));
    all.push_back(toggle("metric_fps", "screen"));
    all.push_back(toggle("metric_latency", "screen"));
    all.push_back(toggle("metric_bitrate", "screen"));
    all.push_back(toggle("metric_loss", "screen"));
    all.push_back(choice("metrics_position", "screen", upTo(6)));
    all.push_back(choice("metrics_color", "screen", upTo(4)));
    all.push_back(choice("metrics_background", "screen", upTo(3)));
    // Accounts
    all.push_back(text("ss_user", "accounts", Kind::Text, 64));
    all.push_back(text("ss_password", "accounts", Kind::Secret, 64));
    all.push_back(text("sgdb", "accounts", Kind::Secret, 64));
    // System
    all.push_back(choice("theme", "system", {0, 1}, Takes::Now));
    all.push_back(toggle("motion", "system", Takes::Now));
    all.push_back(toggle("stream_pause", "system", Takes::Now));
    all.push_back(toggle("log", "system", Takes::Now));
    all.push_back(toggle("debug_mode", "system", Takes::Now));
    // Downloads: in System, as on the console. The notice's answer is not here.
    all.push_back(toggle("live_seeding", "system", Takes::Now));
    all.push_back(range("listen_port", "system", 0, 65535, Takes::Now));
    all.push_back(choice("seed_cache", "system", seeding::cacheChoicesMb(), Takes::Now));
    return all;
}

const Field* find(const std::vector<Field>& fields, const std::string& key) {
    for (const Field& f : fields)
        if (f.key == key)
            return &f;
    return nullptr;
}

bool validate(const std::string& json, const Values& current, const Limits& limits, Values& out,
              std::string& error) {
    out.clear();
    json_error_t parse;
    std::unique_ptr<json_t, decltype(&json_decref)> root(json_loads(json.c_str(), JSON_REJECT_DUPLICATES, &parse),
                                                         json_decref);
    if (!root || !json_is_object(root.get())) {
        error = "json";
        return false;
    }
    const std::vector<Field> all = fields(limits);
    Values next;
    const char* key;
    json_t* value;
    json_object_foreach(root.get(), key, value) {
        const Field* field = find(all, key);
        const auto bad = [&](const std::string& why) {
            error = std::string(key) + ": " + why;
            return false;
        };
        if (!field)
            return bad("unknown");
        Value v;
        v.kind = field->kind;
        switch (field->kind) {
        case Kind::Bool:
            if (!json_is_boolean(value))
                return bad("not_bool");
            v.on = json_is_true(value);
            break;
        case Kind::Choice:
        case Kind::Int: {
            if (!json_is_integer(value))
                return bad("not_integer");
            const json_int_t n = json_integer_value(value);
            if (field->kind == Kind::Choice) {
                bool known = false;
                for (int c : field->choices)
                    known |= c == n;
                if (!known)
                    return bad("not_a_choice");
            } else if (n < field->min || n > field->max) {
                return bad("out_of_range");
            } else if (field->key == "listen_port" && !seeding::validPort((int)n)) {
                return bad("reserved_port");
            }
            v.number = (int)n;
            break;
        }
        case Kind::Text:
        case Kind::Secret: {
            if (!json_is_string(value))
                return bad("not_text");
            v.text = json_string_value(value);
            if (field->key == "sgdb") {
                // As the console takes it: without its spaces.
                std::string clean;
                for (char c : v.text)
                    if (c != ' ' && c != '\t')
                        clean += c;
                v.text = clean;
            }
            if (v.text.size() > field->maxLength)
                return bad("too_long");
            for (unsigned char c : v.text)
                if (c < 0x20 || c == 0x7F)
                    return bad("control_character");
            break;
        }
        }
        next[key] = v;
    }

    // Across fields, as the console checks them.
    const auto now = [&](const std::string& k) -> const Value* {
        const auto it = next.find(k);
        if (it != next.end())
            return &it->second;
        const auto old = current.find(k);
        return old == current.end() ? nullptr : &old->second;
    };
    const Value* guide = now("guide_system");
    const Value* overlay = now("overlay_system");
    if (guide && overlay && guide->number != 0 && guide->number == overlay->number &&
        (next.count("guide_system") || next.count("overlay_system"))) {
        error = std::string(next.count("guide_system") ? "guide_system" : "overlay_system") + ": same_button";
        return false;
    }
    out = std::move(next);
    return true;
}

}  // namespace web::config
