//
//  room_list.hpp
//  Equinox
//
//  The list every room uses: the selected row big in the middle, the others
//  above and below it. One focusable view, so it takes any number of rows.
//

#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>

struct RoomRow {
    std::string title;
    std::string sub;      // under the title, only while it is selected
    std::string value;    // a setting's value: under the title, between arrows
    bool off = false;     // cannot be picked
};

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

    // Keeps the place, or the last row when there are fewer now. Never calls
    // onMove.
    void setCount(size_t count);
    size_t count() const { return total; }
    size_t index() const { return at; }
    // animate: false lands there at once.
    void select(size_t index, bool animate = true);
    // When the row was selected, so a tap that selects does not also pick.
    brls::Time selectedAt() const { return movedAt; }
    // Names only, more of them.
    void setCompact(bool on) { compact = on; }
    size_t pageSize() const { return compact ? 12 : 7; }
    // The selected title's baseline, from the top of the list.
    void setAnchor(float y) { anchor = y; }
    void setTextWidth(float width) { textWidth = width; }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    size_t total = 0, at = 0;
    float position = 0, speed = 0;
    float anchor = 372, textWidth = 480;
    float lift = 0; // the rows above make room for a second title line
    float panned = 0;
    bool compact = false;
    brls::Time movedAt = 0, lastFrame = 0;

    bool step(int direction);
    void tap(float x, float y);
    float rowY(float distance, bool value) const;
};
