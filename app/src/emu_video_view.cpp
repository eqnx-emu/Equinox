//
//  emu_video_view.cpp
//  Equinox
//

#include "emu_video_view.hpp"
#include "emu/VideoDefaults.hpp"
#include "settings_menu.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace brls;
using namespace brls::literals;

namespace {

using Field = std::string emu::VideoDefaults::*;

int indexOf(const std::vector<std::string>& ids, const std::string& id) {
    auto it = std::find(ids.begin(), ids.end(), id);
    return it == ids.end() ? 0 : (int)(it - ids.begin());
}

std::vector<std::string> without(std::vector<std::string> ids,
                                 const std::string& id) {
    ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
    return ids;
}

// One label per id, so dropping an id also drops its label:
// "emu/video/<row>_<id>", with the ':' of ratios such as "8:7" as '_'.
std::vector<std::string> labelsFor(const std::string& row,
                                   const std::vector<std::string>& ids) {
    std::vector<std::string> labels;
    for (std::string id : ids) {
        std::replace(id.begin(), id.end(), ':', '_');
        labels.push_back(brls::getStr("emu/video/" + row + "_" + id));
    }
    return labels;
}

class EmuVideoView : public SettingsMenu {
  public:
    EmuVideoView(const emu::Console& console, const emu::ConsolePaths& paths)
        : path(emu::videoDefaultsPath(paths)), snes(console.slug == "snes"),
          current(emu::readVideoDefaults(path, emu::videoDefaultsFor(console))) {
        getAppletFrameItem()->title = console.name + "  ·  " + "emu/video/title"_i18n;
        fill();
    }

  private:
    const std::string path;
    const bool snes;
    emu::VideoDefaults current;

    void build() override {
        // 8:7 and NTSC only make sense for the SNES picture.
        row("emu/video/size"_i18n, "size", snes ? emu::kSizeIds : without(emu::kSizeIds, "8:7"),
            &emu::VideoDefaults::size);
        row("emu/video/smoothing"_i18n, "smooth", emu::kSmoothIds, &emu::VideoDefaults::smooth);
        row("emu/video/filter"_i18n, "filter", snes ? emu::kFilterIds : without(emu::kFilterIds, "ntsc"),
            &emu::VideoDefaults::filter);
        // The border is hidden in full screen, so it cannot change there.
        if (current.size == "full")
            add("border", "emu/video/border"_i18n, labelsFor("border", {current.border})[0], "", nullptr, nullptr,
                -1, true);
        else
            row("emu/video/border"_i18n, "border", emu::kBorderIds, &emu::VideoDefaults::border);
    }

    // `id` names the label keys, see labelsFor.
    void row(const std::string& title, const std::string& id, const std::vector<std::string>& ids, Field field) {
        choice(id, title, labelsFor(id, ids), indexOf(ids, current.*field), [this, ids, field](int selected) {
            emu::VideoDefaults next = current;
            next.*field = ids[selected];
            if (emu::writeVideoDefaults(path, next))
                current = next;
            else
                Application::notify("emu/video/save_failed"_i18n);
        });
    }
};

} // namespace

View* makeEmuVideoView(const emu::Console& console,
                       const emu::ConsolePaths& paths) {
    return new EmuVideoView(console, paths);
}
