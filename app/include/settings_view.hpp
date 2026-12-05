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
#ifdef EQX_TAILSCALE
class QrView;
#endif

class SettingsView : public SettingsMenu {
  public:
    // group: one of groups().
    // stream: the game being played, for what can change meanwhile.
    explicit SettingsView(const std::string& group, StreamingView* stream = nullptr);
    // One PC's own resolution, FPS and bitrate.
    explicit SettingsView(const Host& pc);
    ~SettingsView() override;

    static const std::vector<std::string>& groups();

  private:
    std::string group;
    StreamingView* stream;
    std::optional<Host> pc;
    MetricsPreview* preview = nullptr;
#ifdef EQX_TAILSCALE
    QrView* qr = nullptr;
    // Fills again when Tailscale's status changes.
    brls::RepeatingTimer watch;
    unsigned seen = 0;
    void away();
#endif

    void build() override;
    void video();
    void audio();
    void controls();
    void shortcuts();
    void input();
    void system();
    void image();
    void feel();
    void playing();
    void pcStream();

    void text(const std::string& key, const std::string& title, const std::string& value, const std::string& now,
              std::function<void(const std::string&)> set, const std::string& info);
    void buttons(const std::string& key, const std::string& message,
                 const std::vector<brls::ControllerButton>& now,
                 std::function<void(std::vector<brls::ControllerButton>)> set);
    void systemButton(const std::string& key, bool guide);
    void layouts();
    void editLayout(int index);
};
