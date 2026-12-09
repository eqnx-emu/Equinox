#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "emu/Console.hpp"
#include "emu/CoverName.hpp"
#include "emu/GameDataJob.hpp"

namespace emu {

// What this session found out about the thumbnail servers, by console and kind
// of image. One thread at a time.
struct ThumbSources {
    using Key = std::pair<std::string, ThumbKind>;
    std::map<Key, bool> libretro;  // has the known image, or is empty
    std::map<Key, bool> mirror;    // set once it has shown the known image
};

// The same image in the GitHub repos libretro's server is filled from.
std::string mirrorUrl(const Console& console, ThumbKind kind, const std::string& candidate);
// A game whose images every healthy server has.
std::string knownThumb(const Console& console);
// GitHub serves a symlink as a text with the target's file name. The name
// without ".png", or empty when it is not a file of the same folder.
std::string linkedThumb(const std::string& text);

// Downloads the first of `names` there is into `dest`, from libretro or, when
// that is empty or does not answer, from the mirror. NotFound only when a
// server that has its known image does not have this one. The Game Boy
// Color's missing ones are then looked for under the Game Boy.
FetchResult fetchThumbFile(const Console& console, ThumbKind kind,
                           const std::vector<std::string>& names, const std::string& dest,
                           DataTransport& transport, ThumbSources& sources);

}  // namespace emu
