//
//  room_list.hpp
//  Equinox
//
//  The list every room uses: the selected row big in the middle, the others
//  above and below it. One focusable view, so it takes any number of rows.
//

#pragma once

#include <borealis.hpp>

#include <cmath>
#include <functional>
#include <string>

struct RoomRow {
    std::string title;
    std::string sub;      // under the title, while isBig
    std::string value;    // a setting's value: under the title, between arrows
    bool off = false;     // cannot be picked
    bool fixed = false;   // the value changes only by picking it
    bool header = false;  // a group's title: small and grey, and the cursor passes it over
};

// The listener of a page action (D-pad left or right): it always takes the
// button, so the focus does not leave the list at its ends; there it sounds
// the error once per press.
bool pageTurned(bool moved);

class RoomList : public brls::Box {
  public:
    RoomList();

    std::function<RoomRow(size_t)> row;
    // Another row was selected.
    std::function<void(size_t)> onMove;
    // A, or a tap on the selected row.
    std::function<void(size_t)> onPick;
    // Left (-1) and right (1) on the selected row. Unset or false: they go on
    // to whatever the list is in.
    std::function<bool(size_t, int)> onSide;
    // A finger that moves beside the rows, by so many pixels: over the
    // details of a room. False: there is nothing to move there, the rows go.
    std::function<bool(float)> onAside;
    // A tap beside the rows, where the room's details are (its cover opens large).
    std::function<void(brls::Point)> onTapAside;

    // Keeps the place, or the last row when there are fewer now. Never calls
    // onMove.
    void setCount(size_t count);
    size_t count() const { return total; }
    size_t index() const { return at; }
    // Selected, or still shrinking after it was: its sub shows.
    bool isBig(size_t i) const { return std::fabs(i - position) < 1; }
    // animate: false lands there at once.
    void select(size_t index, bool animate = true);
    // Names only, more of them.
    void setCompact(bool on) { compact = on; }
    size_t pageSize() const { return compact ? 12 : 7; }
    bool turnPage(int direction);
    // The selected title's baseline, from the top of the list.
    void setAnchor(float y) { anchor = middle = y; }
    // The rows start higher, and more of them fit below.
    void raise(float by) { anchor = middle - by; }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    size_t total = 0, at = 0;
    float position = 0, speed = 0;
    float anchor = 372, middle = 372, textWidth = 480;
    // A title too long for its line slides once to show the rest.
    size_t slidRow = 0;
    std::string slidTitle;
    float slide = 0, rested = 0; // 1: at its end; seconds
    float panned = 0, coast = 0; // pixels under the finger; pixels still to go after it
    bool compact = false, aside = false;
    brls::Time lastFrame = 0;

    bool step(int direction);
    // The rows whose title is a group's title: the cursor passes over them.
    std::function<bool(size_t)> titles() const;
    void moveTo(size_t index, bool animate);
    void pan(float by);
    void tap(float x, float y);
    float rowY(float distance, bool value) const;
};
