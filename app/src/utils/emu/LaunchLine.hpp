#pragma once

#include <functional>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "emu/Console.hpp"
#include "emu/RomScan.hpp"

namespace emu {

// Same rule as the runner: drops '"', bytes < 0x20 and 0x7f.
std::string sanitizeArg(std::string_view value);

// A launch path is usable only as sdmc:/...*.nro; otherwise the Equinox default.
std::string returnPath(const std::string& launchPath);

// "/switch/x.nro" (argv[0] without a device) becomes "sdmc:/switch/x.nro";
// anything else is returned as is.
std::string normalizeLaunchPath(const std::string& launchPath);

// Where Equinox may be, best first, without repeats: the path it was started
// from (when usable), then the README's sdmc:/switch/Equinox/Equinox.nro,
// then sdmc:/switch/Equinox.nro.
std::vector<std::string> returnCandidates(const std::string& launchPath);

// The first candidate for which `exists` is true; nullopt when none is.
std::optional<std::string> pickReturnPath(const std::string& launchPath,
                                          const std::function<bool(const std::string&)>& exists);

enum class Origin { Shelf, Favorites };

struct ResumeToken {
    std::string console;
    Origin origin = Origin::Shelf;
    // No longer read: tokens written before Home had the filter of the Favorites room.
    int filter = -1;
    std::string romFile;
    // From a shortcut on the HOME Menu: the game opens too. Not in the text.
    bool play = false;
};

// "1|snes|shelf|-1|<romFile>"
std::string encodeToken(const ResumeToken& token);
// nullopt when the version is not 1 or the token is malformed.
std::optional<ResumeToken> decodeToken(const std::string& text);

std::string runnerArgs(const Console& console, const ConsolePaths& paths, const RomEntry& rom,
                       const std::string& returnTo, const std::string& token,
                       const std::string& cover = "", const std::string& video = "");

// nx-hbloader copies the next-load line into a 2048-byte buffer with strcpy.
inline constexpr size_t kMaxLaunchLine = 2047;

// The line for envSetNextLoad: the quoted runner path (argv[0]) and runnerArgs.
// Too long, it drops --cover, then --video (both optional); nullopt if it still
// does not fit.
std::optional<std::string> launchLine(const std::string& runner, const Console& console,
                                      const ConsolePaths& paths, const RomEntry& rom,
                                      const std::string& returnTo, const std::string& token,
                                      const std::string& cover, const std::string& video);

// Value after the flag: tokens up to the next "--*" joined by single spaces.
std::optional<std::string> resumeArg(int argc, const char* const* argv, const char* flag = "--resume");

// What a shortcut on the HOME Menu passes to Equinox to play the game.
inline constexpr const char* kPlayFlag = "--play";

// What the runner passes back with --resume: the seconds the game ran, without
// its pause menu, the HOME Menu or sleep. Older runners do not pass it.
inline constexpr const char* kPlayedFlag = "--played";
std::string shortcutArgs(const Console& console, const RomEntry& rom);

}  // namespace emu
