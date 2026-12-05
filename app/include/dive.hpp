//
//  dive.hpp
//  Equinox
//
//  The way into a game: its picture grows until it fills the screen.
//

#pragma once

#include <borealis.hpp>

#include <functional>

class Dive {
  public:
    struct Picture {
        int texture = 0, width = 0, height = 0;
        float x = 0, y = 0, w = 0, h = 0; // where it is on the screen
    };

    ~Dive() { back(); }

    // Then `done` runs: at once without a picture or with reduced motion. The
    // picture is asked for on every frame, as its texture may change.
    void start(std::function<Picture()> picture, std::function<void()> done);
    // Undoes it when nothing took the screen.
    void back();
    bool on() const { return now == this; }

    // Over everything else in the frame.
    static void draw(NVGcontext* vg);
    static void end();

  private:
    inline static Dive* now = nullptr;

    brls::Time since = 0;
    std::function<Picture()> picture;
    std::function<void()> after;
};
