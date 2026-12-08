//
//  library_shots.hpp
//  Equinox
//
//  The screenshots of a game of the library, full screen, one at a time.
//  The pictures are the room's: it downloads them and says where each is.
//  Here only the one shown and its neighbours are decoded.
//

#pragma once

#include "image_decode.hpp"

#include <borealis.hpp>
#include <borealis/core/thread_pool.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>

class RoomHints;

class LibraryShots : public brls::Box {
  public:
    enum class State { Coming, Here, Failed };
    struct Shot {
        State state = State::Coming;
        std::string path;  // once it is here
    };

    // shot: how the picture at an index is doing; asked every frame for the
    // ones kept, so asking is also what starts its download.
    static void open(size_t count, std::function<Shot(size_t)> shot);

    ~LibraryShots() override;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    brls::View* getDefaultFocus() override { return this; }

  private:
    struct Picture {
        State state = State::Coming;
        bool decoding = false;
        ImageTicket ticket = makeImageTicket();
        int texture = 0, width = 0, height = 0;
    };

    LibraryShots(size_t count, std::function<Shot(size_t)> shot);

    size_t count = 0, at = 0;
    std::function<Shot(size_t)> shot;
    std::map<size_t, Picture> kept;
    RoomHints* hints = nullptr;
    // The hints, over the foot of the picture: for a moment after each step,
    // and a touch shows or hides them. The count stays.
    brls::Time hintsUntil = 0;
    bool closing = false;
    brls::ThreadPool reader{1};  // one picture decoded at a time
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    void step(int direction);
    void keep();
    void drop(Picture& picture);
    void close();
};
