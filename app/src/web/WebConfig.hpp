//
//  WebConfig.hpp
//  Equinox
//
//  The settings the browser can change: the rows of Settings on the console
//  that are a value (no button combination to press, no editor), what each
//  accepts, and the check of a change. A change is checked whole before any
//  of it is applied, so nothing invalid reaches settings.json.
//

#pragma once

#include <map>
#include <string>
#include <vector>

namespace web::config {

enum class Kind { Bool, Choice, Int, Text, Secret };
// When a change shows: at once, or when the next game streams.
enum class Takes { Now, NextStream };

struct Field {
    std::string key, group;
    Kind kind = Kind::Bool;
    std::vector<int> choices;  // Choice
    int min = 0, max = 0;      // Int
    size_t maxLength = 0;      // Text, Secret
    Takes takes = Takes::NextStream;
};

struct Value {
    Kind kind = Kind::Bool;
    bool on = false;
    int number = 0;
    std::string text;
};
using Values = std::map<std::string, Value>;

struct Limits {
    int layouts = 2;          // controller layouts saved
    bool console = false;     // the Switch: its system buttons and decoder clock
    int maxKbps = 150000;
};

// A new list each call (the number of layouts changes). Not thread_local:
// on Switch it crashes (see libgamestream/client.cpp).
std::vector<Field> fields(const Limits& limits);
const Field* find(const std::vector<Field>& fields, const std::string& key);

// `json`: {"key": value, ...}, any subset. All or nothing: on false `out`
// is empty and `error` is "<key>: <why>" (or "json"). `current` is what the
// console has now, for the checks across fields.
bool validate(const std::string& json, const Values& current, const Limits& limits, Values& out,
              std::string& error);

}  // namespace web::config
