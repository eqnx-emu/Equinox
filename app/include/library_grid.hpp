//
//  library_grid.hpp
//  Equinox
//
//  The library room as covers: six to a row, the title under each and what is
//  known about it over the cover. One focusable view that draws only the rows
//  on the screen, so it takes any number of games; it keeps the textures of
//  the covers near the screen, those of one page back, and drops the others.
//

#pragma once

#include "image_decode.hpp"

#include <borealis.hpp>
#include <borealis/core/thread_pool.hpp>

#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct GridCard {
    std::string key;    // its texture stays with it when the order changes
    std::string title;
    std::string cover;  // a file, or empty: a plain card with the title
    std::string badge;  // over the cover, or empty
    std::string sources;  // "3 sources", in a corner under the cover, or empty
    bool dim = false;   // faded: it does not fit
};

class LibraryGrid : public brls::Box {
  public:
    static constexpr size_t kColumns = 6;
    // The textures of the covers that left the screen, kept for a page back:
    // one page of the library. About 0.3 MB each at the docked scale (about 14 MB).
    static constexpr size_t kKeptCovers = 8 * kColumns;
    // Textures created per frame: a page of decoded covers comes in a few frames, not in one.
    static constexpr size_t kUploadsPerFrame = 4;

    LibraryGrid();
    ~LibraryGrid() override;

    std::function<GridCard(size_t)> card;
    // Another card was selected.
    std::function<void(size_t)> onMove;
    // A, or a tap on a card.
    std::function<void(size_t)> onPick;

    // Keeps the place, or the last card when there are fewer now. Never
    // calls onMove.
    void setCount(size_t count);
    size_t count() const { return total; }
    size_t index() const { return at; }
    // animate: false lands there at once. Calls onMove when it moved.
    void select(size_t index, bool animate = true);
    // The cards whose covers are kept decoded: the screen and kRowsAround
    // rows around it, which is a whole page of the library. [first, last).
    std::pair<size_t, size_t> nearby() const;
    // Every cover that has a file is decoded, or will not be.
    bool ready();
    // What `card` gives changed: the cards are asked again at the next frame.
    void refresh() { cards.clear(); }
    // Only the card at `index`.
    void refresh(size_t index) { cards.erase(index); }
    // Frees the textures kept for a page back, and the decoded covers not yet uploaded (the grid is
    // hidden, or the images are forgotten).
    void forgetKept();

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    struct Cover {
        std::string path;
        enum class State { Unread, Reading, Shown, None } state = State::Unread;
        ImageTicket ticket = makeImageTicket();
        int texture = 0, width = 0, height = 0;
        unsigned seen = 0;  // the frame it was last near the screen
    };
    // A card as `card` gave it, and its words as drawn: they are measured once.
    struct Shown {
        GridCard card;
        bool measured = false;
        std::string title, titleOn, badge, sources;
        float badgeWidth = 0, sourcesWidth = 0;
        std::vector<std::string> lines;  // of the title, over a card without a cover
    };
    std::map<size_t, Shown> cards;  // by index, until refresh()

    size_t total = 0, at = 0;
    float scroll = 0, goal = 0, speed = 0;
    bool dragging = false;
    unsigned frame = 0;
    brls::Time lastFrame = 0;
    // Touched by the UI thread only.
    std::map<std::string, Cover> covers;
    // A cover that left the screen with its texture: oldest first, at most kKeptCovers.
    struct Kept {
        std::string key;
        Cover cover;
    };
    std::list<Kept> kept;
    // A decoded picture waiting for its texture, which is made in draw().
    struct Upload {
        std::string key;
        ImageTicket ticket;
        unsigned wanted;
        DecodedImage image;
    };
    std::deque<Upload> uploads;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    // Two: a page of covers decodes in half the time of one.
    brls::ThreadPool reader{2};

    bool step(int columns, int rows);
    float lastScroll() const;
    void showSelected(bool animate);
    void tap(float x, float y);
    void drag(const brls::PanGestureStatus& status);
    void read(const std::string& key, Cover& cover);
    void drop(Cover& cover);
    // The cover of a card: its kept texture when it has one and the path is the same.
    Cover& coverOf(const GridCard& shown);
    // A cover that left the screen: its texture is kept, or dropped when it has none.
    void keep(const std::string& key, Cover& cover);
    Shown& shownAt(size_t index);
};
