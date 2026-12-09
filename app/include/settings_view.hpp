//
//  settings_view.hpp
//  Equinox
//
//  A group of the app's settings.
//

#pragma once

#include "Host.hpp"
#include "metrics_hud.hpp"
#include "settings_menu.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class StreamingView;
class QrView;

class SettingsView : public SettingsMenu {
  public:
    // group: one of groups(), or one's "<group>_advanced" rows. With a stream
    // also "stream", the game's menu, and "more", the groups from it.
    // stream: the game being played, for what can change meanwhile.
    explicit SettingsView(const std::string& group, StreamingView* stream = nullptr);
    // One PC's own resolution, FPS and bitrate.
    explicit SettingsView(const Host& pc);
    ~SettingsView() override;

    static const std::vector<std::string>& groups();
    // The two areas of Settings: "area_streaming" and "area_general", and
    // the groups each one lists.
    static const std::vector<std::string>& areas();
    static const std::vector<std::string>& groupsIn(const std::string& area);

  private:
    std::string group;
    StreamingView* stream;
    std::optional<Host> pc;
    MetricsPreview* preview = nullptr;
    QrView* qr = nullptr;
    // Fills again when Tailscale's or the browser manager's status changes.
    brls::RepeatingTimer watch;
    unsigned seen = 0;
#ifdef EQX_TAILSCALE
    void away();
#endif
    void webManager();
    // Saves backup on a Solstice PC, and their restore.
    void pcBackup();
    void restoreFrom(const std::string& console);

    void build() override;
    void video();
    void videoAdvanced();
    void audio();
    void controls();
    void deadZones();
    void shortcuts();
    void input();
    void screen();
    void accounts();
    void system();
    void seedingRows();
    void image();
    void feel();
    void playing();
    void more();
    void area(const std::string& id);
    void pcStream();

    // A screen of its own: beside the game while one streams.
    void open(const std::string& next);
    // A row that opens `next`, which has the rows `rows` adds.
    void advanced(const std::string& next, const std::function<void()>& rows);

    void text(const std::string& key, const std::string& title, const std::string& value, const std::string& now,
              std::function<void(const std::string&)> set, const std::string& info);
    void buttons(const std::string& key, const std::string& message,
                 const std::vector<brls::ControllerButton>& now,
                 std::function<void(std::vector<brls::ControllerButton>)> set);
    void systemButton(const std::string& key, bool guide);
    void layouts();
    void editLayout(int index);
};
