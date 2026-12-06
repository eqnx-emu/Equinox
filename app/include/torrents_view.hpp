//
//  torrents_view.hpp
//  Equinox
//
//  The torrents room: one row per torrent of the queue, with how far the
//  selected one is, and a row that adds one from the .torrent files the user
//  copied to the card.
//

#pragma once

#include "room_menu.hpp"
#include "torrent_service.hpp"

#include <chrono>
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
    int token = 0;
    bool stale = true;
    Clock::time_point last{};
    std::vector<TorrentStatus> shown;  // the last queue read

    void fill();
    const TorrentStatus* selectedTorrent() const;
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
