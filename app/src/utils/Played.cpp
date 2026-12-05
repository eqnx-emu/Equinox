#include "Played.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <numeric>
#include <tuple>

namespace {

constexpr int kDaysToTell = 30;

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
