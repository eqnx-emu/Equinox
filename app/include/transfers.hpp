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

namespace transfers {

// Nested: each suspend needs one resumeAll. `stopped` runs on the UI thread
// once neither service transfers.
void suspend(std::function<void()> stopped);
void resumeAll();
// A suspend is in force: a game may be about to replace the process.
bool suspended();

}  // namespace transfers
