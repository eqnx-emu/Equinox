//
//  ConsoleGames.hpp
//  Equinox
//
//  What the browser manager does to the console's games, beyond what
//  switchgames reads: where a game is and how big, its base, update and
//  add-on content one by one, removing them, and its saves opened read-only
//  for a backup. On a PC: made-up games and saves, to try the page.
//  Each call waits for the system: never on the UI thread.
//

#pragma once

#include "ZipStream.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace consolegames {

struct Usage {
    bool known = false;
    uint64_t sd = 0, nand = 0;               // bytes on each
    uint64_t base = 0, update = 0, dlc = 0;  // bytes of each kind
};
Usage usage(uint64_t id);

enum class Kind { Base, Update, Dlc };
enum class Storage { Sd, Nand, Card, Other };

struct Content {
    uint64_t id = 0;  // title ID: the game's, its update's, or one DLC's
    Kind kind = Kind::Base;
    uint32_t version = 0;
    Storage storage = Storage::Sd;
    uint64_t size = 0;
};
std::vector<Content> contents(uint64_t game);

// content 0: the whole game, its update and DLC (the saves stay). Else one
// update or DLC, the rest of the game untouched.
bool remove(uint64_t game, uint64_t content, std::string& error);

// The game runs now (suspended behind Equinox, or Equinox runs over it).
bool running(uint64_t game);

// One folder per save of `game` (each user's, and the console's own), or of
// every game. Each is mounted read-only only while the zip reads it.
// `titleOf` names a game for the folder names.
std::vector<web::ZipStream::Root> saveRoots(std::optional<uint64_t> game,
                                            const std::function<std::string(uint64_t)>& titleOf);

// A name that is safe as a folder in a zip and on every system.
std::string folderName(const std::string& text);

}  // namespace consolegames
