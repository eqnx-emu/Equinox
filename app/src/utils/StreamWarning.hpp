//
//  StreamWarning.hpp
//  Equinox
//
//  A stream takes the network and the processor for itself: what transfers is
//  paused while it lasts. Before one opens, the user is told when something
//  they would miss is running. No I/O here: the services' snapshots come in.
//

#pragma once

#include "emu/DownloadQueue.hpp"
#include "install_service.hpp"
#include "torrent_service.hpp"

#include <cstddef>
#include <vector>

namespace streamwarn {

// What is running right now. Waiting, paused, finished and failed do not
// count: a stream changes nothing for them that the user would see.
struct Active {
    size_t downloads = 0;  // torrents, and an emulator, a port or the app update
    bool install = false;  // a game being installed, or about to
};

// Covers and game data are small and come back on their own: they are paused
// without a word.
inline Active activeTransfers(const emu::DlOverview& overview, const std::vector<TorrentStatus>& torrents,
                              const std::vector<InstallStatus>& installs) {
    Active active;
    for (const emu::DlGroup& group : overview.groups) {
        const bool large = group.kind == emu::DlKind::Runner || group.kind == emu::DlKind::Port ||
                           group.kind == emu::DlKind::AppUpdate || group.kind == emu::DlKind::PcFile ||
                           group.kind == emu::DlKind::LibraryFile;
        if (large && group.running > 0) active.downloads++;
    }
    for (const TorrentStatus& torrent : torrents)
        if (torrent.state == TorrentState::Running || torrent.state == TorrentState::Verifying ||
            torrent.state == TorrentState::FetchingInfo)
            active.downloads++;
    for (const InstallStatus& install : installs)
        if (install.state == InstallState::Running || install.state == InstallState::Queued) active.install = true;
    return active;
}

enum class Warning { None, Downloads, Install, Both };

// `enabled`: the user has not turned the warning off.
inline Warning warningFor(const Active& active, bool enabled) {
    if (!enabled || (active.downloads == 0 && !active.install)) return Warning::None;
    if (active.downloads == 0) return Warning::Install;
    return active.install ? Warning::Both : Warning::Downloads;
}

}  // namespace streamwarn
