#include "DebugLog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

JsonLine::JsonLine(int64_t unixMs, std::string_view kind) {
    out = "{\"t\":" + std::to_string(unixMs);
    text("k", kind);
}

void JsonLine::key(std::string_view name) {
    if (out.back() != '{')
        out += ',';
    out += '"';
    out += name;
    out += "\":";
}

static std::string fixed(double value, int decimals) {
    char buffer[48];
    std::snprintf(buffer, sizeof buffer, "%.*f", decimals, value);
    return buffer;
}

JsonLine& JsonLine::num(std::string_view name, std::optional<double> value, int decimals) {
    if (!value || !std::isfinite(*value))
        return *this;
    key(name);
    out += fixed(*value, decimals);
    return *this;
}

JsonLine& JsonLine::whole(std::string_view name, std::optional<int64_t> value) {
    if (!value)
        return *this;
    key(name);
    out += std::to_string(*value);
    return *this;
}

JsonLine& JsonLine::flag(std::string_view name, std::optional<bool> value) {
    if (!value)
        return *this;
    key(name);
    out += *value ? "true" : "false";
    return *this;
}

JsonLine& JsonLine::text(std::string_view name, std::optional<std::string_view> value) {
    if (!value)
        return *this;
    key(name);
    out += '"';
    for (unsigned char c : *value) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\u%04x", c);
            out += escaped;
        } else {
            out += (char)c;
        }
    }
    out += '"';
    return *this;
}

JsonLine& JsonLine::list(std::string_view name, const std::vector<double>& values, int decimals) {
    if (values.empty())
        return *this;
    key(name);
    out += '[';
    for (size_t i = 0; i < values.size(); i++) {
        if (i)
            out += ',';
        out += std::isfinite(values[i]) ? fixed(values[i], decimals) : "null";
    }
    out += ']';
    return *this;
}

JsonLine& JsonLine::object(std::string_view name, std::string_view json) {
    key(name);
    out += json;
    return *this;
}

std::string debugSessionId(std::time_t when, uint16_t random) {
    char id[32] = "";
    std::tm local{};
    if (const std::tm* now = std::localtime(&when))
        local = *now;
    std::snprintf(id, sizeof id, "%04d%02d%02d-%02d%02d%02d-%04x", local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec,
                  random);
    return id;
}

std::optional<double> busyPercent(uint64_t idleNow, uint64_t idleBefore, uint64_t ticksNow,
                                  uint64_t ticksBefore) {
    if (ticksNow <= ticksBefore || idleNow < idleBefore)
        return std::nullopt;
    const double idle = double(idleNow - idleBefore) / double(ticksNow - ticksBefore);
    return std::clamp(100.0 * (1.0 - idle), 0.0, 100.0);
}

// Runner files start with "runner-"; the time after it sorts with the sessions.
static std::string_view fileTime(std::string_view name) {
    constexpr std::string_view kRunner = "runner-";
    if (name.starts_with(kRunner))
        name.remove_prefix(kRunner.size());
    return name;
}

std::vector<std::string> debugFilesOverCap(std::vector<DebugFile> files, uint64_t maxBytes,
                                           std::string_view keep) {
    std::sort(files.begin(), files.end(), [](const DebugFile& a, const DebugFile& b) {
        return fileTime(a.name) < fileTime(b.name);
    });
    uint64_t total = 0;
    for (const auto& file : files)
        total += file.bytes;
    std::vector<std::string> remove;
    for (const auto& file : files) {
        if (total <= maxBytes)
            break;
        if (file.name == keep)
            continue;
        remove.push_back(file.name);
        total -= file.bytes;
    }
    return remove;
}

std::string debugFileSession(std::string_view name) {
    constexpr std::string_view kExtension = ".jsonl";
    if (name.ends_with(kExtension))
        name.remove_suffix(kExtension.size());
    return std::string(name);
}

size_t debugBatchEnd(std::string_view data, size_t from, size_t maxBytes) {
    if (from >= data.size())
        return data.size();
    const size_t limit = std::min(data.size(), from + maxBytes);
    if (limit == data.size() && data.back() == '\n')
        return limit;
    const size_t newline = data.rfind('\n', limit - 1);
    if (newline != std::string_view::npos && newline >= from)
        return newline + 1;
    const size_t next = data.find('\n', from);
    return next == std::string_view::npos ? data.size() : next + 1;
}
