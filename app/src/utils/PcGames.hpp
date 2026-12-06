#pragma once

#include "Host.hpp"

#include <map>
#include <mutex>
#include <string>
#include <vector>

// The games each PC had when last seen, in one file, so the list can be shown
// before the PC answers, and the picture of its user, in pc-pictures next to
// it. Safe from any thread.
class PcGames {
  public:
    // Missing or damaged: nothing is known.
    explicit PcGames(std::string path);

    // What tells a PC from the others: its MAC when it reports one, which a new
    // name or address does not change, otherwise its address.
    static std::string keyOf(const Host& host);
    static std::string keyOf(const Host& host, int appId) { return keyOf(host) + "|" + std::to_string(appId); }

    std::vector<App> get(const Host& host) const;
    // True when something changed and save() is needed.
    bool set(const Host& host, const std::vector<App>& games);
    bool forget(const Host& host);
    // The PC's addresses changed.
    bool move(const Host& from, const Host& to);
    // The file with the picture of the PC's user, or empty.
    std::string picture(const Host& host) const;
    // False when it is no JPEG or PNG, or the one already known.
    bool setPicture(const Host& host, const std::string& image);
    // Writes <path>.part, then swaps it in.
    bool save();

  private:
    std::string pictureFile(const Host& host) const;

    const std::string path;
    mutable std::mutex mutex;
    std::mutex writing;
    std::map<std::string, std::vector<App>> games;
};
