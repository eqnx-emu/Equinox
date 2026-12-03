//
//  home_view.hpp
//  Equinox
//
//  The whole app as rooms side by side: the PC's games, one room per console,
//  the favorites, the downloads and the settings. Left and right walk between
//  them; every paired PC is on the floor below the PC room.
//

#pragma once

#include "pc_rooms.hpp"
#include <borealis.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class DownloadsRefresh;
class FavoritesView;
namespace emu {
struct Console;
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
    // The favorites of one PC (index in Settings::hosts()).
    static void openFavorites(int hostIndex);
    // PCs were renamed or removed.
    static void hostsChanged();
    static void streamEnded();
    // A PC was paired from the add PC screen: back to its games.
    static void hostAdded();

  private:
    inline static HomeView* instance = nullptr;

    struct Room {
        std::string id;
        std::function<brls::View*()> make;
        std::function<void()> again; // the user is back in it
        brls::View* page = nullptr;  // once visited
    };
    std::vector<Room> rooms;
    Room hosts;
    PcShelf pcs;
    FavoritesView* favorites = nullptr;

    // The camera. goal grows past the last room, which is next to the first.
    int goal = 0;
    bool below = false;
    float cam = 0, camSpeed = 0, depth = 0, depthSpeed = 0;
    brls::Time lastFrame = 0;
    bool arrived = false, arriving = false;

    std::vector<std::pair<float, float>> tabs; // from and to, on the screen
    std::unique_ptr<DownloadsRefresh> downloads;
    float downloadsProgress = -1; // none
    brls::AppletFrame* frame = nullptr;
    bool presenting = false, appeared = false;

    size_t at() const;
    Room& here() { return below ? hosts : rooms[at()]; }
    // How far a room is from the camera, in rooms.
    float offset(size_t room) const;
    void move(int direction);
    void go(size_t room, bool animate);
    void setBelow(bool down);
    void leave();
    void arrive();
    void showPage(Room& room);
    void removePage(Room& room);
    void placePage(Room& room, float offsetX, float offsetY, float alpha);
    void drawTop(NVGcontext* vg, float x, float y);
    size_t find(const std::string& room) const;

    // selectRom: file name of the game to land on.
    brls::View* makeConsole(const emu::Console& console, const std::string& selectRom = "");
    brls::View* makeSettings();
    void emulatorChanged(const emu::Console& console, bool open);
    void confirmExit();
    // Started by the runner on its way back: opens the room on the game that
    // was played (see emu::setPendingResume).
    void resumeConsole();
};
