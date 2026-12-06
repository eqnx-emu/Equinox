//
//  settings_menu.cpp
//  Equinox
//

#include "settings_menu.hpp"

#include "options_sheet.hpp"

#include <algorithm>

using namespace brls;
using namespace brls::literals;

void SettingsMenu::fill() {
    rows.clear();
    section.clear();
    build();
    setItems(std::move(rows));
    if (onMove)
        onMove();
}

void SettingsMenu::add(const std::string& key, const std::string& title, const std::string& value,
                       const std::string& info, std::function<void()> pick, std::function<void(int)> side,
                       float progress, bool off) {
    RoomItem item;
    item.key = key;
    item.row = {title, "", value, off};
    item.pick = std::move(pick);
    item.side = std::move(side);
    item.info = [value = figures ? value : "", info, progress, section = section] {
        RoomInfo room;
        room.big = value;
        room.progress = progress;
        room.facts = section;
        room.text = info;
        return room;
    };
    rows.push_back(std::move(item));
}

void SettingsMenu::choice(const std::string& key, const std::string& title, const std::vector<std::string>& names,
                          int at, std::function<void(int)> set, const std::string& info) {
    const int count = (int)names.size();
    const auto put = [this, set](int next) {
        set(next);
        fill();
    };
    add(key, title, names[std::clamp(at, 0, count - 1)], info,
        [names, title, at, put] {
            std::vector<OptionsSheet::Item> options;
            for (int i = 0; i < (int)names.size(); i++)
                options.push_back({names[i], [put, i] { put(i); }});
            OptionsSheet::open(title, std::move(options), at);
        },
        [at, count, put](int direction) { put((at + direction + count) % count); });
}

void SettingsMenu::toggle(const std::string& key, const std::string& title, bool on, std::function<void(bool)> set,
                          const std::string& info) {
    const auto flip = [this, on, set] {
        set(!on);
        fill();
    };
    add(key, title, on ? "hints/on"_i18n : "hints/off"_i18n, info, flip, [flip](int) { flip(); });
}

std::vector<std::string> SettingsMenu::titlesOf(const std::function<void()>& more) {
    const size_t before = rows.size();
    const std::string keep = section;
    more();
    std::vector<std::string> titles;
    for (size_t i = before; i < rows.size(); i++)
        titles.push_back(rows[i].row.title);
    rows.erase(rows.begin() + before, rows.end());
    section = keep;
    return titles;
}

void SettingsMenu::amount(const std::string& key, const std::string& title, const Amount& now,
                          std::function<void(int)> set, const std::string& info) {
    add(key, title, now.text, info, nullptr,
        [this, now, set](int direction) {
            set(std::clamp((now.value / now.step + direction) * now.step, now.min, now.max));
            fill();
        },
        (float)(now.value - now.min) / (now.max - now.min));
}
