//
//  launch_intro.hpp
//  Equinox
//
//  The way into a game: the name's strips, as in the opening splash, rise
//  while it opens and slide away to show it.
//

#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>

class LaunchIntro {
  public:
    // A game streamed from a PC: the strips wait, saying it is opening, until
    // ready().
    explicit LaunchIntro(std::string title) : title(std::move(title)) {}

    // The game is on screen under the strips: they leave once they are up.
    void ready();
    // Says why it did not open and what the buttons do.
    void fail(std::string why);
    void retry() { failure.clear(); }
    void cancel() { cancelling = true; }
    bool failed() const { return !failure.empty(); }
    // Until the strips are gone the game gets no input.
    bool covers() const { return !gone; }

    void draw(NVGcontext* vg, float alpha);

    // An emulator or a port: the strips rise and turn into one colour over the
    // whole frame, then `then` runs. It stays until uncover() or the app closes.
    static void cover(std::function<void()> then);
    static void uncover();
    static bool covering() { return coverSince != 0; }
    // Over everything else in the frame.
    static void drawCover(NVGcontext* vg);

  private:
    std::string title, failure;
    brls::Time since = 0;
    float shownAt = -1; // seconds in, once the game showed
    bool cancelling = false, gone = false;

    inline static brls::Time coverSince = 0;
    inline static std::function<void()> afterCover;
};
