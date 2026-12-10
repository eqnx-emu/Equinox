#pragma once

// The games installed on the console: read and opened, never changed. Every
// call waits for the system's services, so none belongs in the UI thread but
// open().

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Played.hpp"

namespace switchgames {

struct Game {
    uint64_t id = 0;
    std::string title, publisher, version;
    bool here = true; // false: its game card is out, or it was archived
    int64_t seconds = 0; // played, as the console counts it (all users)
};

// Empty when the console could not be asked.
std::optional<std::vector<uint64_t>> list();
// What the console has installed, by title id: each game, its update and its
// DLC, with the version each one is at. Empty when the console could not be
// asked. Waits for the system's services like list(): not in the UI thread.
std::unordered_map<uint64_t, uint32_t> installedVersions();
Game read(uint64_t id);
bool isHere(uint64_t id);
// For a game that may have been uninstalled since it was listed. True when in doubt.
bool isPlayable(uint64_t id);
// JPEG, or empty.
std::string icon(uint64_t id);
// Played, in seconds, by the console's statistics (pdm). 0 when unknown.
int64_t playSeconds(uint64_t id);
// What the console logged (pdm) of the program running Equinox since then,
// oldest first. None when it could not be read, or the program was opened or
// closed in between.
std::optional<std::vector<FocusEvent>> focusSince(int64_t since);
// Now, on the user's clock, as pdm stamps its events: std::time() drifts from
// it when Equinox stays open across a sleep or a clock change.
int64_t consoleTime();
// True when the console took the request: it closes Equinox.
bool open(uint64_t id);

// Firmware 21 may compress the names in a game's control data (nacp). This
// puts them back where they used to be.
constexpr size_t kNacpSize = 0x4000;
void expandTitles(uint8_t* nacp);

}  // namespace switchgames
