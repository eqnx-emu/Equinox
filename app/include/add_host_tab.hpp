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

  private:
    void fill();
    void findHost();
    void stopSearchHost();
    void askAddress();
    void connectHost(const Host& host);

    std::vector<Host> found;
    std::string typed;
    bool searching = false;
    uint64_t searchGeneration = 0;
};
