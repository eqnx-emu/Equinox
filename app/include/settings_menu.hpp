//
//  settings_menu.hpp
//  Equinox
//
//  Rows with a value each: the selected one's value is big on the right, with
//  what it does.
//

#pragma once

#include "room_menu.hpp"

#include <functional>
#include <string>
#include <vector>

class SettingsMenu : public RoomMenu {
  public:
    SettingsMenu() : RoomMenu(true) {}

  protected:
    struct Amount {
        int value, min, max, step;
        std::string text;
    };
    std::string section; // shown with the rows that follow
    bool figures = true; // show their value big

    // Adds every row. Runs again after each change.
    virtual void build() = 0;
    void fill();

    // info: what the setting does.
    void add(const std::string& key, const std::string& title, const std::string& value, const std::string& info,
             std::function<void()> pick, std::function<void(int)> side, float progress = -1, bool off = false);
    void choice(const std::string& key, const std::string& title, const std::vector<std::string>& names, int at,
                std::function<void(int)> set, const std::string& info = "");
    void toggle(const std::string& key, const std::string& title, bool on, std::function<void(bool)> set,
                const std::string& info = "");
    void amount(const std::string& key, const std::string& title, const Amount& now, std::function<void(int)> set,
                const std::string& info = "");
    // The titles of the rows `more` adds, without adding them.
    std::vector<std::string> titlesOf(const std::function<void()>& more);

  private:
    std::vector<RoomItem> rows;
};
