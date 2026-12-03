//
//  about_tab.cpp
//  Equinox
//

#include "about_tab.hpp"

using namespace brls;
using namespace brls::literals;

AboutTab::AboutTab() : RoomMenu(true) {
    auto item = [](const std::string& title, const std::string& sub, const RoomInfo& info,
                   const std::string& link = "") {
        RoomItem row{title, {title, sub}, "home/open"_i18n, nullptr, nullptr, [info] { return info; }};
        if (!link.empty())
            row.pick = [link] { Application::getPlatform()->openBrowser(link); };
        return row;
    };
    auto text = [](const std::string& body) {
        RoomInfo info;
        info.text = body;
        return info;
    };

    RoomInfo version = text("about/about"_i18n + "\n\n" + "about/gamedb_credit"_i18n);
    version.big = APP_VERSION;
    RoomInfo coffee = text("about/support_text"_i18n);
    coffee.cover = std::string(BRLS_RESOURCES) + "img/links/buymeacoffee_qr.png";
    std::string thanks;
    for (int i = 1; i <= 6; i++)
        thanks += getStr("about/thanks_" + std::to_string(i)) + "\n";

    setItems({
        item("about/link_github"_i18n, "github.com/eqnx-emu/Equinox", version,
             "https://github.com/eqnx-emu/Equinox"),
        item("about/link_coffee"_i18n, "buymeacoffee.com/luizfbalves", coffee,
             "https://buymeacoffee.com/luizfbalves"),
        item("about/fork_title"_i18n, "github.com/XITRIX/Moonlight-Switch", text("about/fork_text"_i18n),
             "https://github.com/XITRIX/Moonlight-Switch"),
        item("about/thanks"_i18n, "", text(thanks)),
    });
}
