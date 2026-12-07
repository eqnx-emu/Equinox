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

#include <map>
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

// What A does on an entry.
enum class Act {
    Download,  // opens the download sheet
    Choose,    // back to the sheet of a link that waits for its files
    Follow,    // in the queue: shown in the downloads room
    Play,      // a game of the console: opened
};

// The queue first, as in its badge: a game that is installed and downloads or
// installs again is followed, and played once that is over. Only a title ID of
// the console is played: what the installer says it installed has none to open.
inline Act actOf(const Entry& entry, Badge badge, const std::set<uint64_t>& installed, const TorrentStatus* torrent) {
    if (badge == Badge::Installed && entry.titleId && installed.count(entry.titleId)) return Act::Play;
    if (!torrent) return Act::Download;
    return torrent->state == TorrentState::Choosing ? Act::Choose : Act::Follow;
}

// Whether `entry` fits, with the queue as it is. What the other torrents will
// still write is taken from the card; of its own torrent only what is left
// counts, and nothing once it is downloaded.
inline Fitting fittingOf(const Entry& entry, Badge badge, const std::vector<TorrentStatus>& torrents,
                         const Space& space) {
    if (badge == Badge::Installed) return {Fit::NotNeeded, 0};
    const uint64_t size = entry.bytes;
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

// badgeOf and fittingOf of every entry, in the catalog's order: one pass over
// the queue, whatever the size of the catalog.
struct Marked {
    std::vector<Badge> badges;
    std::vector<Fitting> fits;
};

inline Marked markAll(const Catalog& catalog, const std::set<uint64_t>& installed,
                      const std::vector<TorrentStatus>& torrents, const std::vector<InstallStatus>& installs,
                      const Space& space) {
    const auto leftOf = [](const TorrentStatus& torrent) {
        return torrent.state == TorrentState::Done || torrent.bytesTotal < torrent.bytesDone
                   ? uint64_t{0}
                   : torrent.bytesTotal - torrent.bytesDone;
    };
    std::map<std::string, const TorrentStatus*> queued;
    uint64_t committed = 0;
    for (const TorrentStatus& torrent : torrents) {
        queued[torrent.id] = &torrent;
        committed += leftOf(torrent);
    }
    const std::vector<TorrentStatus> none;
    Marked out;
    out.badges.reserve(catalog.entries.size());
    out.fits.reserve(catalog.entries.size());
    for (const Entry& entry : catalog.entries) {
        const auto found = queued.find(entry.id);
        // The few entries in the queue the long way; the rest by what they are.
        if (found != queued.end() || !installs.empty()) {
            const Badge badge = badgeOf(entry, installed, torrents, installs);
            out.badges.push_back(badge);
            out.fits.push_back(fittingOf(entry, badge, torrents, space));
            continue;
        }
        const bool here = entry.titleId && installed.count(entry.titleId);
        out.badges.push_back(here ? Badge::Installed : Badge::None);
        out.fits.push_back(here ? Fitting{Fit::NotNeeded, 0} : fitOf(entry.bytes, entry.bytes, committed, space));
    }
    return out;
}

}  // namespace library
