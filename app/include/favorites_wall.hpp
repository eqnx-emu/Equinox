//
//  favorites_wall.hpp
//  Equinox
//
//  The Home room: the covers of the favorite games, from every PC, this Switch
//  and every console. The selected one is bigger, and only its name shows.
//

#pragma once

#include "dive.hpp"
#include "emu/Console.hpp"
#include "emu/RomScan.hpp"
#include "image_decode.hpp"
#include "pc_rooms.hpp"

#include <borealis.hpp>
#include <borealis/core/thread_pool.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class FavoritesWall : public brls::Box {
  public:
    explicit FavoritesWall(PcShelf& pcs);
    ~FavoritesWall() override;

    // There are no favorites and the user wants some.
    std::function<void()> onEmpty;

    // Back in the room: the favorites, their games or covers may have changed.
    void lookAgain();
    // Back from a console game opened here.
    void select(const std::string& console, const std::string& romFile);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    struct Tile {
        std::string key, title;
        enum class From { Pc, Switch, Emulator } from = From::Pc;
        Host host;
        AppInfo app;
        uint64_t game = 0; // installed on the Switch
        const emu::Console* console = nullptr;
        emu::RomEntry rom;

        enum class Cover { Unread, Reading, Shown, None } cover = Cover::Unread;
        bool asked = false; // the network, for the cover
        bool gone = false;  // the game is not on the console
        ImageTicket ticket = makeImageTicket();
        int texture = 0, width = 0, height = 0;
        float big = 0;

        ~Tile() { drop(); }
        void drop();
    };
    // The tiles and the covers are touched by the UI thread only.
    std::vector<std::unique_ptr<Tile>> tiles;
    PcShelf& pcs;
    size_t at = 0;
    int top = 0; // the first of the rows on the screen
    float scroll = 0, speed = 0;
    bool dragging = false, launching = false;
    brls::Time lastFrame = 0;
    int downloads = 0;
    Dive dive;
    // Cleared on destruction.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    // One cover at a time, and never behind a PC that does not answer.
    brls::ThreadPool reader{1};

    // A few games stand in one row, bigger.
    int columns() const { return tiles.size() <= 4 ? 4 : 6; }
    float scale() const { return 6.0f / columns(); }
    int rows() const;
    int lastTop() const { return std::max(0, rows() - 2); }
    Tile* selected() const { return at < tiles.size() ? tiles[at].get() : nullptr; }
    HostLink* linkOf(const Tile& tile) const;
    std::string sourceOf(const Tile& tile) const;
    void fill();
    void moveTo(size_t index);
    void applyActions();
    bool step(int right, int down);
    void tap(float x, float y);
    void pick();
    void play(Tile& tile);
    void unstar();
    void makeShortcut();

    void loadCovers();
    void read(Tile& tile);
    void ask(Tile& tile);
    brls::Rect placeOf(const Tile& tile, size_t index);
};
