#include "Played.hpp"

#include <jansson.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <numeric>
#include <tuple>

namespace {

constexpr int kDaysToTell = 30;
constexpr int64_t kLongestRun = 24 * 60 * 60;

std::chrono::sys_days dayOf(int64_t when) {
    const std::time_t time = static_cast<std::time_t>(when);
    const std::tm* local = std::localtime(&time);
    if (!local)
        return {};
    return std::chrono::year(local->tm_year + 1900) / (local->tm_mon + 1) / local->tm_mday;
}

}  // namespace

std::vector<size_t> playOrder(const std::vector<Played>& games, int64_t now) {
    const auto rank = [&](size_t i) {
        return std::make_tuple(games[i].running, games[i].when > now ? 1 : games[i].when);
    };
    std::vector<size_t> order(games.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return rank(a) > rank(b); });
    return order;
}

std::optional<int> daysSince(int64_t when, int64_t now) {
    if (when <= 0 || when > now)
        return std::nullopt;
    const auto days = (dayOf(now) - dayOf(when)).count();
    return days >= 0 && days <= kDaysToTell ? std::optional<int>(static_cast<int>(days)) : std::nullopt;
}

std::optional<PlayTime> playTime(int64_t seconds) {
    if (seconds < 60)
        return std::nullopt;
    if (seconds < 60 * 60)
        return PlayTime{seconds / 60, false};
    return PlayTime{seconds / (60 * 60), true};
}

void PlayClock::count(bool on, int64_t nowMs) {
    if (on && since < 0) {
        since = nowMs;
    } else if (!on && since >= 0) {
        total += std::max<int64_t>(0, nowMs - since);
        since = -1;
    }
}

int64_t PlayClock::seconds(int64_t nowMs) const {
    return (total + (since >= 0 ? std::max<int64_t>(0, nowMs - since) : 0)) / 1000;
}

int64_t activeSeconds(const std::vector<FocusEvent>& events, int64_t opened, int64_t now) {
    if (opened <= 0 || now < opened)
        return 0;
    bool focused = true, awake = true;
    int64_t total = 0, last = opened;
    for (const FocusEvent& event : events) {
        if (event.when < last || event.when > now)
            return 0;
        if (focused && awake)
            total += event.when - last;
        last = event.when;
        if (event.kind == FocusEvent::Power)
            awake = !awake;
        else
            focused = event.kind == FocusEvent::In;
    }
    if (!awake)
        return 0;
    if (focused)
        total += now - last;
    return total <= kLongestRun ? total : 0;
}

void readPlayMap(const json_t* object, PlayMap& into) {
    if (!json_is_object(object))
        return;
    const char* source;
    json_t* games;
    json_object_foreach(const_cast<json_t*>(object), source, games) {
        if (!json_is_object(games))
            continue;
        const char* game;
        json_t* value;
        json_object_foreach(games, game, value) {
            if (json_is_integer(value))
                into[source][game] = (int64_t)json_integer_value(value);
        }
    }
}

json_t* writePlayMap(const PlayMap& map) {
    json_t* object = json_object();
    for (const auto& [source, games] : map) {
        json_t* values = json_object();
        for (const auto& [game, value] : games)
            json_object_set_new(values, game.c_str(), json_integer((json_int_t)value));
        json_object_set_new(object, source.c_str(), values);
    }
    return object;
}
