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

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Opens the game when the user confirms it: it closes Equinox. `asked` says
// before that whether the game is on the console. Neither happens once `alive`
// is false.
void openSwitchGame(uint64_t id, const std::string& title, std::shared_ptr<bool> alive,
                    std::function<void(bool here)> asked);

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
    void applyActions();
};

#endif // EQX_EMU_UI
