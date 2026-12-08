//
//  game_list_panel.hpp
//  Equinox
//
//  The games of a console: search, sort, the list and what "download all" is
//  doing.
//

#pragma once

#include "emu/GameDataJob.hpp"
#include "emu/Library.hpp"
#include "room_list.hpp"

#include <borealis.hpp>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class GameListPanel : public brls::Box {
  public:
    GameListPanel();
    ~GameListPanel() override;

    // The query and the sort survive a new set, and the first result becomes
    // the current game (reported through onFocusGame). prepared saves sorting
    // here and is ignored if the query or the sort changed since orderRequest.
    void setItems(std::vector<emu::LibraryItem> items, emu::PreparedOrder prepared);
    // The query and sort to prepare an order for, off the UI thread.
    emu::PreparedOrder orderRequest() const;
    // One game's name, year or genre changed; the order follows, at once or,
    // while held, when the hold ends.
    void setItem(size_t index, emu::LibraryItem item);
    // A download of many games renames them one after another: sorting the
    // whole library again for each would be wasted, and the rows would keep
    // moving under the user. Held, the order waits for the end.
    void holdOrder(bool hold);
    // The line under the selected game.
    std::function<std::string(size_t)> subtitle;
    std::function<void(size_t)> onPlay;
    // A tap beside the rows, over the room's details.
    std::function<void(brls::Point)> onTapAside;
    // The top line says the folder is being read.
    void setScanning(bool on) { scanning = on; }
    // After the count: the emulator has an update.
    std::string notice;

    // The batch of "download all". done counts finished games, so the line
    // reads "Downloading min(done + 1, total) of total". A running batch
    // clears the stop notice; missing is the number of games without data.
    void setBatch(bool running, size_t done, size_t total, int percent, size_t missing);
    // The notice stays until the user tries again, or leaves the screen.
    // None and Cancelled clear it, like no value.
    void setBatchStopped(std::optional<emu::DataStop> stop);

    // The items shown within `radius` places of that item, in display order:
    // `radius` before it and `radius` from it on. Empty when it is not shown.
    std::vector<size_t> itemsAround(size_t index, size_t radius) const {
        if (index >= shownAt.size() || shownAt[index] >= shown.size())
            return {};
        const size_t place = shownAt[index];
        const size_t from = place > radius ? place - radius : 0;
        const size_t to = std::min(place + radius, shown.size());
        return std::vector<size_t>(shown.begin() + from, shown.begin() + to);
    }
    // Selects that game; when the filter hides it, the first result.
    void selectGame(size_t index);

    std::string batchActionLabel() const;
    bool batchActionAvailable() const;
    void openSearch();
    void openSort();
    // Names big, or more of them at once.
    void toggleMode();
    void downloadAllOrCancel();

    // The current game changed. nullopt: nothing matches the search, or there
    // are no games.
    std::function<void(std::optional<size_t>)> onFocusGame;
    // Also "Try again" after a stop.
    std::function<void()> onDownloadAll, onRetry, onCancel;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    enum class Batch { Idle, Running, Done, Stopped };

    std::vector<emu::LibraryItem> items;
    std::vector<size_t> shown;   // indexes into items, in display order
    std::vector<size_t> shownAt; // for each item, its place in shown, or none
    bool orderHeld = false;
    bool orderStale = false; // setItem changed the order while it was held
    std::optional<size_t> current;
    std::string query;
    int sort = 0;
    bool scanning = false;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    bool running = false;
    size_t batchDone = 0, batchTotal = 0, missing = 0;
    int batchPercent = 0;
    std::optional<emu::DataStop> stopped;

    RoomList* list = nullptr;

    // ready: the new order when it is already known.
    void applyOrder(std::vector<size_t>* ready = nullptr);
    void applyBatch();
    void setCurrent(std::optional<size_t> next);
    Batch batchState() const;
    std::string topLine() const;
    void setQuery(const std::string& text);
    void chooseSort(int value);
};
