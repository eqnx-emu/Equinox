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

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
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
// that is installed and downloading again says Downloading. One that installs
// as it downloads says what its download does until that is over.
inline Badge badgeOf(const Entry& entry, const std::set<uint64_t>& installed,
                     const std::vector<TorrentStatus>& torrents,
                     const std::vector<InstallStatus>& installs) {
    const auto streaming = [&](const std::string& id) {
        for (const TorrentStatus& torrent : torrents)
            if (torrent.id == id && torrent.stream && torrent.state != TorrentState::Done) return true;
        return false;
    };
    for (const InstallStatus& install : installs) {
        if (install.id != entry.id || (install.streamed && streaming(install.id))) continue;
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

// Of one that installs as it downloads: the download and the install as one,
// 100 only once both are over.
inline int streamPercent(const TorrentStatus& torrent, const InstallStatus* install) {
    const uint64_t total = torrent.bytesTotal + (install ? install->bytesTotal : 0);
    const uint64_t done = torrent.bytesDone + (install ? install->bytesDone : 0);
    if (install && install->state == InstallState::Done && torrent.state == TorrentState::Done) return 100;
    return total == 0 ? 0 : static_cast<int>(std::min<uint64_t>(99, done * 100 / total));
}

// What A does on an entry.
enum class Act {
    None,      // only details: nothing to download or open
    Download,  // opens the download sheet
    Choose,    // back to the sheet of a link that waits for its files
    Follow,    // in the queue: shown in the downloads room
    Play,      // a game of the console: opened
};

// The queue first, as in its badge: a game that is installed and downloads or
// installs again is followed, and played once that is over. Only a title ID of
// the console is played: what the installer says it installed has none to open.
// An entry without a magnet has nothing to download: only details.
inline Act actOf(const Entry& entry, Badge badge, const std::set<uint64_t>& installed, const TorrentStatus* torrent) {
    if (badge == Badge::Installed && entry.titleId && installed.count(entry.titleId)) return Act::Play;
    if (entry.id.empty()) return Act::None;
    if (!torrent) return Act::Download;
    return torrent->state == TorrentState::Choosing ? Act::Choose : Act::Follow;
}

// What a torrent will still write.
inline uint64_t leftOf(const TorrentStatus& torrent) {
    return torrent.state == TorrentState::Done || torrent.bytesTotal < torrent.bytesDone
               ? 0
               : torrent.bytesTotal - torrent.bytesDone;
}

// Whether `entry` fits, with the queue as it is. What the other torrents will
// still write is taken from the card; of its own torrent only what is left
// counts, and nothing once it is downloaded.
inline Fitting fittingOf(const Entry& entry, Badge badge, const std::vector<TorrentStatus>& torrents,
                         const Space& space) {
    if (badge == Badge::Installed) return {Fit::NotNeeded, 0};
    // Only details: there is no download to fit.
    if (entry.id.empty()) return {Fit::NotNeeded, 0};
    const uint64_t size = entry.bytes;
    uint64_t toDownload = size, committed = 0;
    for (const TorrentStatus& torrent : torrents) {
        const uint64_t left = leftOf(torrent);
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
        const auto found = entry.id.empty() ? queued.end() : queued.find(entry.id);
        // The few entries in the queue the long way; the rest by what they are.
        if (found != queued.end() || !installs.empty()) {
            const Badge badge = badgeOf(entry, installed, torrents, installs);
            out.badges.push_back(badge);
            out.fits.push_back(fittingOf(entry, badge, torrents, space));
            continue;
        }
        const bool here = entry.titleId && installed.count(entry.titleId);
        out.badges.push_back(here ? Badge::Installed : Badge::None);
        // Only details: there is no download to fit.
        out.fits.push_back(here || entry.id.empty() ? Fitting{Fit::NotNeeded, 0}
                                                   : fitOf(entry.bytes, entry.bytes, committed, space));
    }
    return out;
}

// The marks of a catalog kept with the queue. A step of a download moves only
// its percent, which is read when it is drawn: nothing is marked again. A new
// state, a new torrent or install, or one gone, marks its own entry again.
// Every entry is marked again only for a new catalog, console or free space
// (`everything`), or once what the queue will still write moved by kDrift: what
// the other entries need is judged against it.
class Marker {
  public:
    static constexpr uint64_t kDrift = 1ull << 30;

    struct Update {
        bool all = false;             // every entry was marked again
        bool moved = false;           // a badge or a fit is not what it was
        std::vector<size_t> touched;  // when not all: the entries marked again
    };

    Update update(const Catalog& catalog, const std::unordered_map<std::string, size_t>& byId,
                  const std::set<uint64_t>& installed, const std::vector<TorrentStatus>& torrents,
                  const std::vector<InstallStatus>& installs, const Space& space, bool everything) {
        // What moves a mark: a torrent's state and whether it has its file list; an install's state.
        std::map<std::string, std::pair<TorrentState, bool>> nowTorrents;
        uint64_t left = 0;
        for (const TorrentStatus& torrent : torrents) {
            nowTorrents[torrent.id] = {torrent.state, torrent.bytesTotal > 0};
            left += leftOf(torrent);
        }
        std::map<std::string, InstallState> nowInstalls;
        for (const InstallStatus& install : installs)
            nowInstalls[install.id] = install.state;

        Update out;
        const uint64_t drift = left > left_ ? left - left_ : left_ - left;
        if (everything || marked_.badges.size() != catalog.entries.size() || drift >= kDrift) {
            Marked next = markAll(catalog, installed, torrents, installs, space);
            out.all = true;
            out.moved = next.badges != marked_.badges || next.fits.size() != marked_.fits.size();
            for (size_t i = 0; !out.moved && i < next.fits.size(); i++)
                out.moved = next.fits[i].fit != marked_.fits[i].fit;
            marked_ = std::move(next);
            left_ = left;
            passes_++;
        } else {
            std::set<std::string> ids;
            differ(torrents_, nowTorrents, ids);
            differ(installs_, nowInstalls, ids);
            for (const std::string& id : ids) {
                const auto found = byId.find(id);
                if (found == byId.end() || found->second >= catalog.entries.size()) continue;
                const size_t i = found->second;
                const Badge badge = badgeOf(catalog.entries[i], installed, torrents, installs);
                const Fitting fit = fittingOf(catalog.entries[i], badge, torrents, space);
                out.moved = out.moved || badge != marked_.badges[i] || fit.fit != marked_.fits[i].fit;
                marked_.badges[i] = badge;
                marked_.fits[i] = fit;
                out.touched.push_back(i);
            }
        }
        torrents_ = std::move(nowTorrents);
        installs_ = std::move(nowInstalls);
        return out;
    }

    const Marked& marked() const { return marked_; }
    // The passes over every entry since the start.
    size_t passes() const { return passes_; }

  private:
    // The keys of `a` and `b` that are in one only, or with another value.
    template <typename Map>
    static void differ(const Map& a, const Map& b, std::set<std::string>& ids) {
        for (const auto& [id, value] : a) {
            const auto found = b.find(id);
            if (found == b.end() || found->second != value) ids.insert(id);
        }
        for (const auto& [id, value] : b)
            if (!a.count(id)) ids.insert(id);
    }

    Marked marked_;
    std::map<std::string, std::pair<TorrentState, bool>> torrents_;
    std::map<std::string, InstallState> installs_;
    uint64_t left_ = 0;
    size_t passes_ = 0;
};

}  // namespace library
