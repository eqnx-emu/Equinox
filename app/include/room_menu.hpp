//
//  room_menu.hpp
//  Equinox
//
//  A room's rows on the left and what is known about the selected one on the
//  right.
//

#pragma once

#include "room_details.hpp"
#include "room_list.hpp"

#include <borealis.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct RoomItem {
    std::string key; // keeps its place when the rows change
    RoomRow row;
    std::string hint; // what A does
    std::function<void()> pick;
    std::function<void(int)> side; // left (-1) and right (1) change the value
    std::function<RoomInfo()> info;
};

class RoomMenu : public brls::Box {
  public:
    // underHeader: in a screen of its own, below the frame's title.
    explicit RoomMenu(bool underHeader = false);
    ~RoomMenu() override;

    // The selected row stays selected; when it is gone, its neighbour is.
    void setItems(std::vector<RoomItem> items);
    void select(const std::string& key);
    void raise(float by) { list->raise(by); }
    bool turnPage(int direction) { return list->turnPage(direction); }
    size_t index() const { return list->index(); }
    // The key of the selected row, or empty.
    std::string selected() const;
    // The details again: more is known about the same row.
    void refresh();
    // The value of the row of `key`, if it is there.
    void setValue(const std::string& key, const std::string& value);
    // A small line above the list.
    std::string top;
    std::function<void()> onMove;
    // The same row for a moment: worth asking the network about it.
    std::function<void()> onSettled;

    RoomDetails* getDetails() { return details; }
    brls::View* getDefaultFocus() override { return list; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  protected:
    // Cleared on destruction.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  private:
    std::vector<RoomItem> items;
    RoomList* list = nullptr;
    RoomDetails* details = nullptr;
    float lift = 0;
    unsigned settling = 0;
    bool filling = false;

    void moved(bool fresh);
};
