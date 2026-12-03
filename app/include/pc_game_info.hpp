//
//  pc_game_info.hpp
//  Equinox
//
//  What is known about a game of a PC. The PC only gives its name and cover;
//  the rest comes from the Steam store, found by that name, and stays on disk.
//

#pragma once

#include "GameStreamClient.hpp"
#include "Settings.hpp"

#include <functional>
#include <string>

struct PcGameInfo {
    std::string cover, shot; // files, or empty
    std::string facts, text;
};

// What is on disk. UI thread.
PcGameInfo pcGameInfo(const Host& host, const AppInfo& app);

// Fetches what is missing, off the UI thread, then runs `changed` on it if
// anything came. Asked once per game while the app runs. online: the PC
// answers, so it can give the cover.
void fetchPcGameInfo(const Host& host, const AppInfo& app, bool online, std::function<void()> changed);
