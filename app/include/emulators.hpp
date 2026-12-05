//
//  emulators.hpp
//  Equinox
//
//  Installs, updates and removes the consoles' emulators. An install is a
//  download like the others: its dialog can be left, and it goes on.
//

#pragma once

#include "emu/Console.hpp"
#include "emu/RunnerManifest.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Emulators {

// Opened: a first install the user waited for. Changed: anything else.
enum class Event { Opened, Changed };
using Listener = std::function<void(const emu::Console&, Event)>;
void listen(Listener listener);

bool installed(const emu::Console& console);
// What the SD card says about a console's emulator. Reading it opens files:
// the emulators room reads it off the UI thread and builds its rows from it.
struct Disk {
    bool runner = false;
    std::optional<emu::Installed> record;
    int roms = -1;
};
Disk readDisk(const emu::Console& console);
bool installed(const emu::Console& console, const Disk& disk);
// What the last check found, if any.
std::optional<emu::Manifest> latest(const emu::Console& console);
bool updateWaiting(const emu::Console& console);
// What that check means for the installed one, or empty.
std::string notice(const emu::Console& console);
std::string notice(const emu::Console& console, const Disk& disk);

// Installs the emulator, updates it or says it is up to date.
void install(const emu::Console& console);
// Asks for every installed emulator's newest version now, and updates the ones
// that have one. Says once how it went.
void updateAll();
// Looking, downloading, or how many updates are known; or empty.
std::string updateAllState();
// The same, from the disks of emu::consoles(), in that order.
std::string updateAllState(const std::vector<Disk>& disks);
// Asks first.
void remove(const emu::Console& console);
// At most once a day, asks whether the installed emulators have a newer
// version. Silent when offline.
void checkUpdates();

} // namespace Emulators

// "11,4 MB"
std::string emuSizeText(uint64_t bytes);
// "Snes9x"
std::string emuRunnerName(const emu::Manifest& manifest);
// "Snes9x  ·  v1.0.0"
std::string emuRunnerLine(const emu::Console& console);
std::string emuRunnerLine(const emu::Console& console, const std::optional<emu::Installed>& record);
// How a look at the ROM folder that the user asked for ended.
std::string emuScanNotice(size_t found);
