//
//  torrents_view.hpp
//  Equinox
//
//  The torrents room: one row per torrent of the queue, with how far the
//  selected one is, and a row that adds one from the .torrent files the user
//  copied to the card. A finished one with .nsp or .nsz files can be
//  installed on the console: the row then follows the installation.
//

#pragma once

#include "install_service.hpp"
#include "room_menu.hpp"
#include "torrent_service.hpp"

#include <chrono>
#include <map>
#include <string>
#include <vector>

class TorrentsView : public RoomMenu {
  public:
    TorrentsView();
    ~TorrentsView() override;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    using Clock = std::chrono::steady_clock;

    // Service events only mark the view stale; it reads the queue again at
    // most a few times a second, while it is drawn.
    int token = 0, installToken = 0;
    bool stale = true;
    Clock::time_point last{};
    std::vector<TorrentStatus> shown;  // the last queue read
    std::map<std::string, InstallStatus> installs;  // by torrent, read with it

    void fill();
    const TorrentStatus* selectedTorrent() const;
    const InstallStatus* installOf(const std::string& id) const;
    RoomInfo infoOf(const std::string& id) const;
    // Y: pauses everything, or resumes it when nothing runs and something
    // is paused.
    bool resumesAll() const;
    void applyActions();
    void confirmCancel(const TorrentStatus& torrent);
    // What can be done with a finished one.
    void openFinished(const TorrentStatus& torrent);
    void openAdd();
};

// From start, for as long as the app runs: one notification each time a full
// card pauses a torrent, whatever screen is open.
void watchTorrentDiskStops();
// From start too: when an installation ends, the Switch room reads the
// console again and the user is asked about the downloaded files; a failed
// one is said.
void watchInstalls();
// Once, when the app opens: installations the last session left in the
// middle are resumed or cleaned up, as the user says.
void offerInterruptedInstalls();
