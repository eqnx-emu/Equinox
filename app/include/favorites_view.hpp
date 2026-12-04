//
//  favorites_view.hpp
//  Equinox
//
//  The room of favorite games, from every PC and console or from one of them:
//  Left and right change which.
//

#pragma once

#include "emu/Console.hpp"
#include "emu/LaunchLine.hpp"
#include "emu/RomScan.hpp"
#include "room_menu.hpp"
#include <Settings.hpp>

#include <map>
#include <string>
#include <vector>

class FavoritesView : public RoomMenu {
  public:
    FavoritesView();

    // Favorites may have changed elsewhere.
    void fill();
    // Only the favorites of that PC (index in Settings::hosts()).
    void showHost(int hostIndex);
    // Back from a game opened here: the same filter, when it can still show
    // the game, and the same game.
    void resume(const emu::ResumeToken& token);

  private:
    // Where favorites come from: a PC or a console.
    struct Source {
        int host = -1;
        std::string console;
        std::string name;
    };
    std::vector<Source> sources;
    size_t filter = 0; // 0 is all of them, then the sources in order
    // Each PC is asked once whether it is on.
    enum class Pc { Asking, On, Away };
    std::map<std::string, Pc> pcs;
    bool launching = false;

    void readSources();
    void step(int direction);
    void addPcGames(std::vector<RoomItem>& rows, int hostIndex);
    void addConsoleGames(std::vector<RoomItem>& rows, const emu::Console& console);
    void play(const emu::Console& console, const emu::RomEntry& rom);
    void checkHost(const Host& host);
    void unstar();
    void makeShortcut();
};
