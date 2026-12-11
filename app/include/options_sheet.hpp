//
//  options_sheet.hpp
//  Equinox
//
//  A list of actions that takes the place of the room's own list, with the
//  rest of the room still beside it. B or a touch outside closes it; picking
//  a row closes it and then runs that row.
//

#pragma once

#include <borealis.hpp>

#include <functional>
#include <string>
#include <vector>

class OptionsSheet : public brls::Box {
  public:
    struct Item {
        std::string label;
        std::function<void()> action;
        std::string sub;
        bool off = false; // shown, but not to be picked
        bool header = false; // a group's title: grey and small, and the cursor passes it over

        // A group's title, the row above the rows it groups.
        static Item heading(const std::string& label) { return Item{label, nullptr, "", true, true}; }
    };

    static void open(const std::string& title, std::vector<Item> items, size_t selected = 0);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    bool isTranslucent() override { return true; }

  private:
    OptionsSheet(const std::string& title, std::vector<Item> items, size_t selected);

    std::string title;
    std::vector<Item> items;
};
