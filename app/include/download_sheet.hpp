//
//  download_sheet.hpp
//  Equinox
//
//  Everything a download is asked about, in one place and before it starts:
//  which files of the torrent, where their packages install, and the button
//  that queues it. A magnet link asks its peers for the file list while the
//  sheet is open; B then leaves nothing in the queue.
//

#pragma once

#include "LibraryQuery.hpp"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <string>
#include <vector>

// What is free on the card and on the internal memory, as the installer sees
// it. False when the card does not say. May be called off the UI thread.
bool readInstallSpace(library::Space& space);

class DownloadSheet : public brls::Box {
  public:
    // A game of the library: its link goes to the queue to ask for the file
    // list, and leaves it again if the sheet is cancelled.
    static void openMagnet(const std::string& title, const std::string& magnet);
    // A .torrent of the card: nothing is queued before the button.
    static void openTorrent(const std::string& path);
    // One that is in the queue already and waits for its files (a link the
    // app was closed on). B leaves it there.
    static void openQueued(const std::string& id);
    // The sheet is open on this torrent: nobody else needs to say it waits.
    static bool deciding(const std::string& id);

    ~DownloadSheet() override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    bool isTranslucent() override { return true; }
    brls::View* getDefaultFocus() override { return this; }

  private:
    enum class Phase { Fetching, Failed, Ready };
    enum class Slot { None, All, File, Stream, After, Card, Internal, Go, Retry };
    struct Place {
        Slot slot = Slot::None;
        size_t file = 0;
    };
    struct Layout {
        float listTop = 0, listBottom = 0, modeTop = 0, diskTop = 0, goTop = 0;
        float end = 0;  // the bottom of what scrolls
        size_t listRows = 0, modeRows = 0, diskRows = 0;
    };

    DownloadSheet(const std::string& title, const std::string& id, bool mine);

    std::string title, id, torrentPath;
    bool mine = false;      // the sheet put it in the queue: cancelling takes it out
    bool decided = false, closing = false, leaving = false;
    Phase phase = Phase::Fetching;
    std::string error;
    brls::Time openedAt = 0, fetchSince = 0, polledAt = 0, lastFrame = 0, listedAt = 0;

    TorrentInfo info;
    std::vector<library::PickFile> files;
    std::vector<bool> on;
    library::Picked picked;
    library::Space space;
    bool spaceKnown = false;
    uint64_t committed = 0;
    library::Disks disks;
    library::Where wanted = library::Where::Card;
    // Its packages install as it downloads (Settings: the first answer). Asked
    // only when packages are on.
    bool stream = false;

    size_t cursor = 0;
    float scroll = 0, velocity = 0, lastY = 0;
    brls::Time lastPan = 0;
    bool panning = false;

    void poll();
    void ready(TorrentInfo next);
    void count();
    void hints();
    Layout layout() const;
    size_t slots() const;
    Place placeOf(size_t slot) const;
    void move(int by);
    void show(size_t slot);
    void act(Place place);
    void toggleAll();
    bool streaming() const { return stream && picked.packages > 0; }
    void confirm();
    // After the seeding notice, when it is still to be answered: then start.
    void submit(bool streamed);
    void start(bool streamed);
    void close();
    void tap(float x, float y);
};
