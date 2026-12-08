#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "emu/Console.hpp"

namespace emu {

struct GameInfo {
    uint32_t crc = 0;
    std::string name, genre, developer, publisher, franchise;
    int players = 0, year = 0;
    // Slug of the database it came from ("gb" in gb.tsv): a Game Boy Color
    // game saved as .gb is still the Game Boy Color's.
    std::string system;
};

class GameDb {
  public:
    // False when the header is not "#equinox-gamedb<TAB>1"; the db is then empty.
    bool loadText(const std::string& text, const std::string& system = "");
    // The file's name without ".tsv" is the system of its games.
    bool loadFile(const std::string& path);
    // All of them in one; returns the ones that could not be read.
    std::vector<std::string> loadFiles(const std::vector<std::string>& paths);
    const GameInfo* find(uint32_t crc) const;
    size_t size() const { return games_.size(); }

  private:
    std::vector<GameInfo> games_;  // sorted by crc
};

// Bundled databases of a console; none outside the app build.
std::vector<std::string> gameDbPaths(const Console& console);

}  // namespace emu
