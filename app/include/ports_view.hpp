//
//  ports_view.hpp
//  Equinox
//
//  Games ported to the Switch: installed from the Homebrew App Store, opened,
//  updated and removed here.
//

#pragma once

#if defined(EQX_EMU_UI)

#include "Ports.hpp"
#include "downloads_view.hpp"
#include "room_menu.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>

class PortsView : public RoomMenu {
  public:
    PortsView();
    ~PortsView() override;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    enum class Catalog { Loading, Ready, Offline };

    Catalog state = Catalog::Loading;
    std::map<std::string, ports::Package> packages;
    std::map<std::string, ports::Installed> installed;
    // The program to open of each port on the card. One without a record was
    // put there by the player: it opens, and stays theirs.
    std::map<std::string, std::string> programs;
    std::map<std::string, emu::DlResult> failures; // why the last install stopped
    std::set<std::string> removing, imagesAsked;
    std::string query;
    emu::DlOverview shown;
    int token = 0;
    DownloadsRefresh refresher;

    void loadCatalog();
    void loadImage();
    void fill();
    void openSearch();
    void readRecord(const std::string& id);
    RoomItem itemOf(const ports::Port& port);
    const ports::Package* packageOf(const std::string& id) const;
    const emu::DlGroup* downloadOf(const std::string& id) const;
    bool updateWaiting(const std::string& id) const;
    bool changeable(const std::string& id) const;
    bool playable(const std::string& id) const;
    void install(const std::string& id);
    void remove(const ports::Port& port);
    void openOptions();
};

#endif // EQX_EMU_UI
