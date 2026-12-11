//
//  options_sheet.hpp
//  Equinox
//
//  A list of actions that takes the place of the room's own list, with the
//  rest of the room still beside it. B closes it and then goes back to the
//  sheet it was opened from, if there is one; a touch outside closes every
//  sheet; picking a row closes it and then runs that row.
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

    // onBack, when given, is what B returns to after this sheet closes (a submenu's parent).
    static void open(const std::string& title, std::vector<Item> items, size_t selected = 0,
                     std::function<void()> onBack = nullptr);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    bool isTranslucent() override { return true; }

  private:
    OptionsSheet(const std::string& title, std::vector<Item> items, size_t selected, std::function<void()> onBack);

    std::string title;
    std::vector<Item> items;
    std::function<void()> onBack;
};
