//
//  switch_view.hpp
//  Equinox
//
//  The games installed on this Switch: shown and opened, never changed.
//

#pragma once

#if defined(EQX_EMU_UI)

#include "SwitchGames.hpp"
#include "room_menu.hpp"

#include <map>
#include <vector>

class SwitchView : public RoomMenu {
  public:
    SwitchView();

    // What is installed may have changed.
    void load();

  private:
    enum class State { Reading, Ready, Failed };

    State state = State::Reading;
    bool loading = false;
    std::map<uint64_t, switchgames::Game> games;

    void readNext(std::vector<uint64_t> ids, size_t from);
    void fill();
    void open(const switchgames::Game& game);
};

#endif // EQX_EMU_UI
