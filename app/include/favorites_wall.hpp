//
//  favorites_wall.hpp
//  Equinox
//
//  The Home room: the favorite games, from every PC, this Switch and every
//  console, the last one opened first. Without favorites, the latest games.
//

#pragma once

#include "Played.hpp"
#include "emu/Console.hpp"
#include "emu/RomScan.hpp"
#include "image_decode.hpp"
#include "pc_rooms.hpp"

#include <borealis.hpp>
#include <borealis/core/thread_pool.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class FavoritesWall : public brls::Box {
  public:
    explicit FavoritesWall(PcShelf& pcs);
    ~FavoritesWall() override;

    // There is no game and the user wants some.
    std::function<void()> onEmpty;

    // Back in the room or from a game: what it shows may have changed.
    void lookAgain();
    // A PC answered. The selected game stays where it is.
    void pcsChanged();
    // Back from a console game opened here.
    void select(const std::string& console, const std::string& romFile);

    void willDisappear(bool resetState) override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    enum class From { Pc, Switch, Emulator };
    struct Game {
        std::string key, title;
        From from = From::Pc;
        Host host;
        AppInfo app;
        uint64_t id = 0; // installed on the Switch
        const emu::Console* console = nullptr;
        emu::RomEntry rom;
    };
    struct Tile : Game {
        Played played;
        enum class Cover { Unread, Reading, Shown, None } cover = Cover::Unread;
        bool asked = false; // the network, for the cover
        bool gone = false;  // the game is not on the console
        int64_t switchSeconds = 0; // a Switch game's time played, read with its cover
        ImageTicket ticket = makeImageTicket();
        int texture = 0;
        int width = 0, height = 0;    // of the cover, also once its texture is dropped
        float left = 0, w = 0, h = 0; // in the row, not selected
        float big = 0, pushed = 0;    // pushed: by the selected one

        ~Tile() { drop(); }
        void drop();
    };
    // Over the row: the game the selection stopped on.
    struct Picture {
        std::string key, title;
        From from = From::Pc;
        std::string asked; // the game it was last asked for
        ImageTicket ticket = makeImageTicket();
        int texture = 0, width = 0, height = 0;
        bool whole = false; // not as wide as its place: over itself, darker
    };
    // The tiles and the pictures are touched by the UI thread only.
    std::vector<std::unique_ptr<Tile>> tiles;
    std::optional<std::vector<Game>> recent; // shown instead of the favorites
    bool searching = false, left = false;
    std::string wanted; // to be selected once the recent games are known
    Picture picture;
    PcShelf& pcs;
    size_t at = 0;
    float scroll = 0, goal = 0, speed = 0;
    bool dragging = false, launching = false;
    bool settled = false; // the covers are read, so the row has its final widths
    brls::Time lastFrame = 0, movedAt = 0;
    int downloads = 0;
    // Cleared on destruction.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    // Never behind a PC that does not answer.
    brls::ThreadPool reader{1}, painter{1};

    Tile* selected() const { return at < tiles.size() ? tiles[at].get() : nullptr; }
    HostLink* linkOf(const Game& game) const;
    Played playedOf(const Game& game) const;
    bool starred(const Game& game) const;
    std::string aboutOf(const Tile& tile) const;

    std::vector<Game> favorites() const;
    void findRecent();
    // inPlace: the selected game keeps its place, whatever the order says.
    void fill(bool inPlace);
    void pick();
    void play(Tile& tile);
    void toggleStar();

    void layout();
    float lastScroll() const;
    void moveTo(size_t index);
    void showSelected();
    bool step(int games);
    bool turnPage(int direction);
    void drag(const brls::PanGestureStatus& status);
    void tap(float x, float y);
    void applyActions();

    void loadCovers();
    void read(Tile& tile);
    void ask(Tile& tile);
    void loadPicture();
    brls::Rect placeOf(const Tile& tile);
    brls::Rect placeOf(const Picture& shown);
    void drawName(NVGcontext* vg, const Tile& tile, float x, float y);
    void drawPicture(NVGcontext* vg);
    void drawTile(NVGcontext* vg, Tile& tile, bool on);
};
