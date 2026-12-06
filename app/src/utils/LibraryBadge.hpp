//
//  LibraryBadge.hpp
//  Equinox
//
//  What is known about a library entry on this console: installed, or where
//  its torrent is in the queue.
//

#pragma once

#include "LibraryCatalog.hpp"
#include "LibraryQuery.hpp"
#include "install_service.hpp"
#include "torrent_service.hpp"

#include <set>
#include <vector>

namespace library {

enum class Badge {
    None,
    Fetching,    // the magnet link asks for its file list
    Choosing,    // waits for the choice of files
    Queued,
    Downloading,
    Paused,
    Failed,
    Finished,    // downloaded, not installed
    Installing,
    Installed,   // its title ID is a game of the console, or its packages were installed
};

// `installed`: the title IDs of the console's games. An entry without a title
// ID is never Installed by it. The queue comes before the console: a game
// that is installed and downloading again says Downloading.
inline Badge badgeOf(const Entry& entry, const std::set<uint64_t>& installed,
                     const std::vector<TorrentStatus>& torrents,
                     const std::vector<InstallStatus>& installs) {
    for (const InstallStatus& install : installs) {
        if (install.id != entry.id) continue;
        if (install.state == InstallState::Queued || install.state == InstallState::Running)
            return Badge::Installing;
        if (install.state == InstallState::Done) return Badge::Installed;
    }
    for (const TorrentStatus& torrent : torrents) {
        if (torrent.id != entry.id) continue;
        switch (torrent.state) {
        case TorrentState::FetchingInfo:
            return Badge::Fetching;
        case TorrentState::Choosing:
            return Badge::Choosing;
        case TorrentState::Queued:
            return Badge::Queued;
        case TorrentState::Verifying:
        case TorrentState::Running:
            return Badge::Downloading;
        case TorrentState::Paused:
            return Badge::Paused;
        case TorrentState::Failed:
            return Badge::Failed;
        case TorrentState::Done:
            return entry.titleId && installed.count(entry.titleId) ? Badge::Installed : Badge::Finished;
        }
    }
    return entry.titleId && installed.count(entry.titleId) ? Badge::Installed : Badge::None;
}

// Whether `entry` fits, with the queue as it is. What the other torrents will
// still write is taken from the card; of its own torrent only what is left
// counts, and nothing once it is downloaded.
inline Fitting fittingOf(const Entry& entry, Badge badge, const std::vector<TorrentStatus>& torrents,
                         const Space& space) {
    if (badge == Badge::Installed) return {Fit::NotNeeded, 0};
    const uint64_t size = sizeBytes(entry.size);
    uint64_t toDownload = size, committed = 0;
    for (const TorrentStatus& torrent : torrents) {
        const uint64_t left = torrent.state == TorrentState::Done || torrent.bytesTotal < torrent.bytesDone
                                  ? 0
                                  : torrent.bytesTotal - torrent.bytesDone;
        if (torrent.id != entry.id) committed += left;
        // A magnet without its file list has no total yet: the catalog's size stands.
        else if (torrent.state == TorrentState::Done || torrent.bytesTotal > 0) toDownload = left;
    }
    return fitOf(size, toDownload, committed, space);
}

}  // namespace library
