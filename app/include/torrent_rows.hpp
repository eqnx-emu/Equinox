//
//  torrent_rows.hpp
//  Equinox
//
//  The torrents of the downloads room: one row per torrent of the queue, with
//  how far the selected one is, and a row that adds one from the .torrent
//  files the user copied to the card. A finished one with .nsp or .nsz files
//  can be installed on the console: the row then follows the installation.
//

#pragma once

#include "install_service.hpp"
#include "room_menu.hpp"
#include "torrent_service.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

class TorrentRows {
  public:
    // `changed` runs on the UI thread when the queue or an installation
    // moved: the owner reads again when it sees fit.
    explicit TorrentRows(std::function<void()> changed);
    ~TorrentRows();
    TorrentRows(const TorrentRows&) = delete;
    TorrentRows& operator=(const TorrentRows&) = delete;

    // The key of a torrent's row, and the torrent of a key (or null).
    static std::string keyOf(const std::string& id) { return "torrent:" + id; }
    const TorrentStatus* find(const std::string& key) const;

    void read();  // the queue and the installations, again
    bool empty() const { return shown.empty(); }
    // One row per torrent, then the one that adds a torrent. `refresh` runs
    // after a row changed the queue.
    void addRows(std::vector<RoomItem>& rows, const std::function<void()>& refresh) const;

    // X on a torrent's row: what it says, and what it does.
    std::string cancelHint(const TorrentStatus& torrent) const;
    void cancel(const TorrentStatus& torrent) const;

    // For "pause all" and the room's summary.
    size_t downloading() const;  // downloading, verifying, waiting or asking for its files
    size_t paused() const;
    void pauseAll() const;
    void resumePaused() const;

  private:
    int token = 0, installToken = 0;
    std::vector<TorrentStatus> shown;               // the last queue read
    std::map<std::string, InstallStatus> installs;  // by torrent, read with it

    const InstallStatus* installOf(const std::string& id) const;
    RoomInfo infoOf(const std::string& id) const;
    // What can be done with a finished one.
    void openFinished(const TorrentStatus& torrent) const;
};

// "11,4 MB", in the unit that keeps the number short.
std::string torrentSizeText(uint64_t bytes);
// Why a torrent or a magnet link was not taken, in the user's language.
// `pieceLength`: of the torrent, when it was refused for its pieces.
std::string torrentRefusalText(TorrentRefusal refusal, uint64_t pieceLength = 0);
// The files of a magnet link that waits for the choice: each row turns one
// on or off, the first row queues the ones that are on.
void chooseTorrentFiles(const std::string& id);

// From start, for as long as the app runs: one notification each time a full
// card pauses a torrent, whatever screen is open.
void watchTorrentDiskStops();
// From start too: a magnet link whose files are to be chosen says so once.
void watchMagnets();
// From start too: when an installation ends, the Switch room reads the
// console again and the user is asked about the downloaded files; a failed
// one is said.
void watchInstalls();
// Once, when the app opens: installations the last session left in the
// middle are resumed or cleaned up, as the user says.
void offerInterruptedInstalls();
