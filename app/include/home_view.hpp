//
//  home_view.hpp
//  Equinox
//
//  The whole app as rooms side by side: the favorites, the PC's games, the ones
//  installed on the Switch, the emulators, the ports, the user's library, the
//  downloads and the settings. L and R walk between them.
//  Below the PC room is every paired PC; below the emulators, one room per
//  console, side by side too.
//

#pragma once

#include "pc_rooms.hpp"
#include <borealis.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class DownloadsRefresh;
class FavoritesWall;
class LibraryView;
class SwitchView;
namespace emu {
struct Console;
}
namespace Emulators {
struct Disk;
}

class HomeView : public brls::Box {
  public:
    HomeView();
    ~HomeView() override;

    void willAppear(bool resetState) override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    brls::View* getDefaultFocus() override;

    static brls::View* create();

    // The rooms have no header; screens opened from them bring it back.
    static void presentWithHeader(brls::View* from, brls::View* view);

    // The floor with every PC, and back up.
    static void openHosts();
    static void closeHosts();
    // PCs were renamed or removed.
    static void hostsChanged();
    static void streamEnded();
    // A package was installed: the Switch room reads the console again.
    static void installedChanged();
    // To the downloads room, on the row with this key.
    static void showDownload(const std::string& key);
    // A PC was paired from the add PC screen: back to its games.
    static void hostAdded(const Host& host);

  private:
    inline static HomeView* instance = nullptr;
    // True while no other screen covers Home.
    static bool onTop();

    struct Room {
        std::string id;
        std::function<brls::View*()> make;
        std::function<void()> again; // the user is back in it
        brls::View* page = nullptr;  // once visited
    };
    struct Floor {
        std::vector<Room> rooms;
        // The camera. goal grows past the last room, which is next to the first.
        int goal = 0;
        float cam = 0, speed = 0;
        std::vector<std::pair<float, float>> tabs; // from and to, on the screen

        size_t at() const { return wrap(goal); }
        size_t nearest() const;
        size_t wrap(int place) const;
        // How far a room is from the camera, in rooms.
        float offset(size_t room) const;
        void turnTo(size_t room);
        size_t find(const std::string& id) const;
    };
    Floor main, hosts, consoles;
    Floor* under = &hosts; // the one the camera goes down to
    PcShelf pcs;
    FavoritesWall* favorites = nullptr;
    RoomMenu* emulators = nullptr;
    SwitchView* installed = nullptr;
    LibraryView* library = nullptr;

    bool below = false;
    float depth = 0, depthSpeed = 0;
    brls::Time lastFrame = 0;
    bool arrived = false, arriving = false;

    std::unique_ptr<DownloadsRefresh> downloads;
    float downloadsProgress = -1; // none
    brls::AppletFrame* frame = nullptr;
    bool presenting = false, appeared = false;

    Floor& level() { return below ? *under : main; }
    Room& here() { return level().rooms[level().at()]; }
    bool move(int direction);
    void go(Floor& floor, size_t room, bool animate);
    void goUp();
    void leave();
    void arrive();
    void showPage(Room& room);
    void removePage(Room& room);
    void placePage(Room& room, float offsetX, float offsetY, float alpha);
    void drawTop(NVGcontext* vg, float x, float y);
    void drawTabs(NVGcontext* vg, Floor& floor, float x, float base, float right);

    void openConsole(const emu::Console& console, bool animate);
    brls::View* makeFavorites();
    brls::View* makeEmulators();
    // Reads the emulators off the UI thread, then fills the room.
    void fillEmulators();
    void fillEmulators(const std::vector<Emulators::Disk>& disks);

    // selectRom: file name of the game to land on.
    brls::View* makeConsole(const emu::Console& console, const std::string& selectRom = "");
    brls::View* makeSettings();
    void emulatorChanged(const emu::Console& console, bool open);
    void confirmExit();
    // Started by the runner on its way back: opens the room on the game that
    // was played (see emu::setPendingResume).
    void resumeConsole();
};
