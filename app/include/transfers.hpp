//
//  transfers.hpp
//  Equinox
//
//  Everything that transfers in the background, as one: the download queue,
//  the torrent and the installer. Whatever needs the network, the SD card or the process
//  for itself (a stream, a game launch, an update) suspends here. UI thread.
//

#pragma once

#include <functional>
#include <string>

namespace transfers {

// Nested: each suspend needs one resumeAll. `stopped` runs on the UI thread
// once neither service transfers.
void suspend(std::function<void()> stopped);
void resumeAll();
// A suspend is in force: a game may be about to replace the process.
bool suspended();

// Before what suspends them: says what will pause and asks, when something
// runs and the user still wants to be told (one setting for every such
// warning). `words` is the group of its texts: "streaming/pause_warning" for a
// stream, "switch/pause_warning" for a game of the console. `go` runs at once
// when there is nothing to say.
void warnThen(const std::string& words, std::function<void()> go);

}  // namespace transfers
