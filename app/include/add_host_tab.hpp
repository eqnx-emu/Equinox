//
//  add_host_tab.hpp
//  Moonlight
//
//  Created by XITRIX on 26.05.2021.
//

#pragma once

#include "GameStreamClient.hpp"
#include "Settings.hpp"
#include "room_menu.hpp"

#include <cstdint>
#include <string>
#include <vector>

class AddHostTab : public RoomMenu {
  public:
    AddHostTab();
    ~AddHostTab() override;

    // Connects to the PC and pairs it with a new PIN, unless it is paired.
    static void connectHost(const Host& host);

  private:
    void fill();
    void findHost();
    void stopSearchHost();
    void askAddress();

    std::vector<Host> found;
    std::string typed;
    bool searching = false;
    uint64_t searchGeneration = 0;
};
