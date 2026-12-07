//
//  seeding.hpp
//  Equinox
//
//  Live seeding as the app shows it: the settings put in the torrent engine,
//  the notice before the first torrent that would share, and what a row says
//  of a torrent that shares its pieces.
//

#pragma once

#include "torrent_service.hpp"

#include <cstdint>
#include <functional>

namespace seeding {

// Puts Settings' live seeding, port and seed cache in the torrent engine.
// Live seeding goes on only once the notice is answered.
// UI thread: at start, before TorrentService::start, and after each change.
void apply();

// What a torrent shares now.
struct Sharing {
    bool on = false;        // finished, and sending to other peers
    int64_t upBps = 0;      // now
    int64_t sentBytes = 0;  // since the app opened
};
Sharing sharingOf(const TorrentStatus& torrent);

// Before a torrent starts. With live seeding on and the notice never
// answered, shows it: "Understood" keeps it on, the other answer turns live
// seeding off; either way `go` runs after. Else `go` runs at once. UI thread.
// Closed without an answer, nothing runs and it is asked again next time.
void beforeTorrent(std::function<void()> go);

}  // namespace seeding
