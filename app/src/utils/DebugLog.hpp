#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Debug mode writes JSON lines (docs/debug-mode.md). A value that is not
// known is left out of the line.
class JsonLine {
  public:
    JsonLine() : out("{") {}  // a nested object
    JsonLine(int64_t unixMs, std::string_view kind);

    JsonLine& num(std::string_view key, std::optional<double> value, int decimals = 1);
    JsonLine& whole(std::string_view key, std::optional<int64_t> value);
    JsonLine& flag(std::string_view key, std::optional<bool> value);
    JsonLine& text(std::string_view key, std::optional<std::string_view> value);
    JsonLine& list(std::string_view key, const std::vector<double>& values, int decimals = 0);
    // `json` must already be valid JSON (an object made by another JsonLine).
    JsonLine& object(std::string_view key, std::string_view json);

    // The line with its newline, or the bare object for object().
    std::string line() const { return out + "}\n"; }
    std::string bare() const { return out + "}"; }

  private:
    void key(std::string_view name);
    std::string out;
};

// YYYYMMDD-HHMMSS-xxxx, local time.
std::string debugSessionId(std::time_t when, uint16_t random);

// A counter that only grows during a connection and starts again on the next
// one: what it grew by since `before`.
inline uint64_t grewBy(uint64_t now, uint64_t before) { return now >= before ? now - before : now; }

// Percent of the time a core was busy, from its idle ticks and the ticks that
// went by. Empty when no time went by.
std::optional<double> busyPercent(uint64_t idleNow, uint64_t idleBefore, uint64_t ticksNow,
                                  uint64_t ticksBefore);

struct DebugFile {
    std::string name;  // <session>.jsonl or runner-<time>-<core>.jsonl
    uint64_t bytes = 0;
};

// The files to delete, oldest first, so the rest fit in `maxBytes`. `keep` (the
// file being written) is never one of them.
std::vector<std::string> debugFilesOverCap(std::vector<DebugFile> files, uint64_t maxBytes,
                                           std::string_view keep);

// The session id a card file is sent with: its name without ".jsonl".
std::string debugFileSession(std::string_view name);

// Where the request that starts at `from` ends: at most `maxBytes` later and
// after a newline. A single longer line is sent alone.
size_t debugBatchEnd(std::string_view data, size_t from, size_t maxBytes);
