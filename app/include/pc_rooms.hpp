//
//  pc_rooms.hpp
//  Equinox
//
//  The room with a PC's games, and the one below it with every paired PC.
//

#pragma once

#include "host_link.hpp"
#include "room_menu.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// The paired PCs and the one whose games are shown: the first that is on,
// until the user picks another.
class PcShelf {
  public:
    std::function<void()> onChanged;

    // The PCs changed.
    void rebuild();
    // Asks every PC again.
    void refresh();
    const std::vector<std::shared_ptr<HostLink>>& all() const { return links; }
    std::shared_ptr<HostLink> current() const { return at < links.size() ? links[at] : nullptr; }
    void choose(size_t index);

  private:
    std::vector<std::shared_ptr<HostLink>> links;
    size_t at = 0;
    bool byUser = false;

    void changed();
};

class PcGamesView : public RoomMenu {
  public:
    explicit PcGamesView(PcShelf& shelf);
    void fill();

  private:
    PcShelf& shelf;
    bool updating = false;
    std::string shownPc;
    bool browsed = false;    // the user moved in that PC's list
    bool remembered = false; // that list was from the last time

    const AppInfo* game() const;
    void applyActions();
    void openOptions();
};

class HostsView : public RoomMenu {
  public:
    explicit HostsView(PcShelf& shelf);
    void fill();

  private:
    PcShelf& shelf;

    void openOptions();
};
