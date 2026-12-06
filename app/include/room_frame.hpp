//
//  room_frame.hpp
//  Equinox
//
//  The frame around every screen: the current room behind it, the title on the
//  wall and what each button does on the floor.
//

#pragma once

#include "look.hpp"

#include <borealis.hpp>

#include <string>

constexpr float kHintSquare = 34;

// As printed on the controller, or empty.
std::string buttonName(int button);
void drawButton(NVGcontext* vg, const std::string& name, float x, float y, float width, NVGcolor square,
                NVGcolor letter);

// What the buttons do where the focus is, as squares with a letter. A tap on
// one is a press of that button.
class RoomHints : public brls::Box {
  public:
    RoomHints();
    ~RoomHints() override;

  private:
    brls::VoidEvent::Subscription hintsChanged, runLoop;
    bool stale = true, focused = false;

    void fill();
    brls::View* focusHere();
#if !defined(PLATFORM_SWITCH)
    void readKeyboard();
#endif
};

class RoomFrame : public brls::AppletFrame {
  public:
    RoomFrame() { setup(); }
    explicit RoomFrame(brls::View* content) : AppletFrame(content) { setup(); }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

    static brls::View* create() { return new RoomFrame(); }

  protected:
    virtual void drawWall(NVGcontext* vg, float x, float y) { look::drawRoom(vg, look::current(), x, y); }

  private:
    void setup();
};
