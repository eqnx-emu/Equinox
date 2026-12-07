//
//  downloads_view.hpp
//  Equinox
//
//  The downloads room: one row per console and kind (covers, game data, the
//  emulator) and one for the app update, with how far the selected one is.
//  After them, one row per torrent and the row that adds one.
//

#pragma once

#include "emu/DownloadQueue.hpp"
#include "room_menu.hpp"
#include "torrent_rows.hpp"

#include <chrono>
#include <functional>
#include <string>

// Service events only mark the view stale; it reads the queue again at most
// this often, while it is drawn.
class DownloadsRefresh {
  public:
    // Subscribes; `refresh` runs from tick(). The destructor unsubscribes,
    // so no event reaches a destroyed owner.
    explicit DownloadsRefresh(std::function<void()> refresh);
    ~DownloadsRefresh();
    DownloadsRefresh(const DownloadsRefresh&) = delete;
    DownloadsRefresh& operator=(const DownloadsRefresh&) = delete;

    // From the owner's draw: refreshes when stale and the interval has passed.
    void tick();
    void now();  // refreshes at once
    // Something else the owner shows changed: stale, as after a service event.
    void touch() { stale_ = true; }

    // The progress of the group's running task, or 0 when it is not the one
    // last seen running.
    float progressOf(const emu::DlGroup& group) const;

  private:
    using Clock = std::chrono::steady_clock;

    std::function<void()> refresh_;
    int token_ = 0;
    bool stale_ = true;
    Clock::time_point last_{};
    std::string runningId_;
    float progress_ = 0;
};

class DownloadsView : public RoomMenu {
  public:
    DownloadsView();

    // The rows as they are now, with this one selected.
    void reveal(const std::string& key);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    DownloadsRefresh refresher;
    emu::DlOverview shown;  // the last overview read
    TorrentRows torrents;

    void fill();
    const emu::DlGroup* selectedGroup() const;
    const TorrentStatus* selectedTorrent() const { return torrents.find(selected()); }
    RoomInfo infoOf(const std::string& key) const;
    // Y: pauses everything, or resumes it when nothing runs and something
    // is paused.
    bool resumesAll() const;
    void applyActions();
};

// "2 downloading  ·  1 paused", empty when nothing is active or paused. The
// torrents downloading and paused count with the groups.
std::string downloadsSummary(const emu::DlOverview& overview, size_t torrentsDownloading = 0,
                             size_t torrentsPaused = 0);

// From start, for as long as the app runs: one notification each time a full
// card pauses the downloads, whatever screen is open.
void watchDiskStops();
