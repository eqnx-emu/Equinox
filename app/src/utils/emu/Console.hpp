#pragma once

#include <string>
#include "emu/DataRoot.hpp"
#include <vector>

namespace emu {

struct Console {
    std::string slug;
    std::string name;
    std::vector<std::string> extensions;
    std::string libretroSystem;
    std::string repo;
    int protocol = 0;
    unsigned cardColorTop = 0, cardColorBottom = 0;
    // Tag on the card ("SNES") and its color.
    std::string shortName;
    unsigned cardAccent = 0;
};

struct ConsolePaths {
    std::string roms, saves, states, covers, emulator, runner, installed;
    std::string snaps, titles, meta;
};

const std::vector<Console>& consoles();
const Console* findConsole(const std::string& slug);
// Game Boy games live with the Game Boy Color's (folder, runner), but their
// images and data are listed under the Game Boy. Not in consoles().
const Console& gameBoy();
// The system a ROM's images and data are under: the Game Boy for a .gb on the
// Game Boy Color, else the console. `romName` is the file or, in an archive,
// its ROM.
const Console& systemOf(const Console& console, const std::string& romName);
// False when the console's games are disc images of hundreds of MB: hashing one
// on the Switch takes too long, so its game data is looked up by file name only.
bool hashesRoms(const Console& console);
ConsolePaths pathsFor(const Console& console, const std::string& root = kDataRoot);
// Creates every folder; true when all of them exist afterwards.
bool ensureFolders(const ConsolePaths& paths);

#if defined(EQX_FAKE_EMU)
// Desktop testing: a runner file for each console, so their screens open.
// The games are whatever is in <data root>/roms/<slug>; none opens.
void seedFakeConsole();
#endif

}  // namespace emu
