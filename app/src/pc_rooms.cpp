//
//  pc_rooms.cpp
//  Equinox
//

#include "pc_rooms.hpp"

#include "PcGames.hpp"
#include "add_host_tab.hpp"
#include "forwarder_maker.hpp"
#include "helper.hpp"
#include "home_view.hpp"
#include "options_sheet.hpp"
#include "pc_game_info.hpp"
#include "settings_view.hpp"

#include <algorithm>

using namespace brls;
using namespace brls::literals;

namespace {

void addPc(View* from) {
    auto* screen = new AddHostTab();
    screen->getAppletFrameItem()->title = "hosts/add_screen"_i18n;
    HomeView::presentWithHeader(from, screen);
}

RoomItem addPcItem(View* from) {
    return {"new", {"hosts/add_title"_i18n}, "hosts/add_action"_i18n, [from] { addPc(from); }, nullptr, [] {
                RoomInfo info;
                info.text = "hosts/add_body"_i18n;
                return info;
            }};
}

void toggleFavorite(const Host& host, const AppInfo& app) {
    if (Settings::instance().is_favorite(host, app.app_id))
        Settings::instance().remove_favorite(host, app.app_id);
    else
        Settings::instance().add_favorite(host, App{app.name, app.app_id});
}

RoomInfo gameInfo(const HostLink& link, const AppInfo& app) {
    const PcGameInfo known = pcGameInfo(link.getHost(), app);
    RoomInfo info;
    info.cover = known.cover;
    if (!known.shot.empty())
        info.shots = {known.shot};
    info.placeholder = app.name;
    info.facts = known.facts;
    const std::string time =
        playTimeText(Settings::instance().play_seconds("pc", PcGames::keyOf(link.getHost(), app.app_id)));
    if (!time.empty())
        info.facts += (info.facts.empty() ? "" : "  ·  ") + time;
    info.text = known.text;
    return info;
}

std::string gameKey(const AppInfo& app) { return "game:" + std::to_string(app.app_id); }

} // namespace

// MARK: - PcShelf

void PcShelf::rebuild() {
    const std::shared_ptr<HostLink> was = current();
    for (const auto& link : links)
        link->onChanged = nullptr;
    links.clear();
    for (const Host& host : Settings::instance().hosts()) {
        links.push_back(HostLink::make(host));
        links.back()->onChanged = [this] { changed(); };
    }
    at = 0;
    bool kept = false;
    for (size_t i = 0; was && i < links.size(); i++)
        if (PcGames::keyOf(links[i]->getHost()) == PcGames::keyOf(was->getHost())) {
            at = i;
            kept = true;
        }
    byUser = byUser && kept;
    changed();
}

void PcShelf::refresh() {
    for (const auto& link : links)
        link->refresh();
}

void PcShelf::choose(size_t index) {
    at = index;
    byUser = true;
    if (onChanged)
        onChanged();
}

void PcShelf::changed() {
    const std::shared_ptr<HostLink> now = current();
    if (!byUser && (!now || (!now->online() && !now->showsApps())))
        for (HostState wanted : {HostState::ONLINE, HostState::RUNNING})
            for (size_t i = links.size(); i-- > 0;)
                if (links[i]->getState() == wanted)
                    at = i;
    if (onChanged)
        onChanged();
}

// MARK: - PcGamesView

PcGamesView::PcGamesView(PcShelf& shelf) : shelf(shelf) {
    registerAction("hosts/title"_i18n, BUTTON_X, [](View*) {
        HomeView::openHosts();
        return true;
    });
    registerAction("app_list/star"_i18n, BUTTON_Y, [this](View*) {
        if (const AppInfo* app = game()) {
            toggleFavorite(this->shelf.current()->getHost(), *app);
            fill();
        }
        return true;
    });
    registerAction("hosts/options"_i18n, BUTTON_START, [this](View*) {
        openOptions();
        return true;
    });
    onMove = [this] {
        if (!updating)
            browsed = true;
        applyActions();
    };
    onSettled = [this] {
        const auto link = this->shelf.current();
        const AppInfo* app = game();
        if (!app)
            return;
        std::shared_ptr<bool> token = alive;
        fetchPcGameInfo(link->getHost(), *app, link->online(), [this, token] {
            if (*token)
                refresh();
        });
    };
    fill();
}

const AppInfo* PcGamesView::game() const {
    const auto link = shelf.current();
    if (link && link->showsApps())
        for (const AppInfo& app : link->getApps())
            if (gameKey(app) == selected())
                return &app;
    return nullptr;
}

void PcGamesView::applyActions() {
    const auto link = shelf.current();
    const AppInfo* app = game();
    if (app)
        updateActionHint(BUTTON_Y, Settings::instance().is_favorite(link->getHost(), app->app_id)
                                       ? "app_list/unstar"_i18n
                                       : "app_list/star"_i18n);
    setActionAvailable(BUTTON_Y, app != nullptr);
    setActionAvailable(BUTTON_START, app || (link && link->online()));
}

void PcGamesView::openOptions() {
    const auto link = shelf.current();
    const AppInfo* app = game();
    std::vector<OptionsSheet::Item> items;
#if defined(EQX_EMU_UI)
    if (app)
        items.push_back({"forwarder/make"_i18n, [shortcut = shortcutTo(link->getHost(), App{app->name, app->app_id})] {
                             makeShortcut(shortcut);
                         }});
#endif
    if (link->online())
        items.push_back({"app_list/reload_app_list"_i18n, [link] { link->refresh(); }});
    // Quitting asks first (HostLink::quitRunningApp).
    if (link->getState() == HostState::RUNNING)
        items.push_back({"home/host_quit"_i18n, [link] { link->quitRunningApp(); }});
    OptionsSheet::open(app ? app->name : link->getHost().hostname, std::move(items));
}

void PcGamesView::fill() {
    const std::shared_ptr<HostLink> link = shelf.current();
    if (!link) {
        top = "";
        setItems({addPcItem(this)});
        return;
    }
    top = link->getHost().hostname + "  ·  " + link->statusText();
    const auto plain = [&](const std::string& text) {
        return [link, text] {
            RoomInfo info;
            info.placeholder = link->getHost().hostname;
            info.facts = link->address();
            info.text = text;
            return info;
        };
    };

    std::vector<RoomItem> rows;
    const bool waiting = !link->showsApps() &&
                         (link->getState() == HostState::FETCHING || (link->online() && link->getError().empty()));
    if (waiting) {
        rows.push_back({"wait", {"hosts/status_fetching"_i18n, "", "", true}, "", nullptr, nullptr, plain("")});
    } else if (link->getState() == HostState::ASLEEP) {
        rows.push_back({"wake", {"hosts/action_wake"_i18n, link->getHost().hostname}, "hosts/wake"_i18n,
                        [link] { link->wake(); }, nullptr, plain(link->statusText())});
        rows.push_back({"retry", {"hosts/action_retry"_i18n, link->getHost().hostname}, "",
                        [link] { link->refresh(); }, nullptr, plain(link->statusText())});
    } else if (link->getState() == HostState::UNREACHABLE) {
        rows.push_back({"retry", {"hosts/action_retry"_i18n, link->getHost().hostname}, "",
                        [link] { link->refresh(); }, nullptr, plain(link->statusText())});
    } else if (!link->isPaired()) {
        rows.push_back({"pair", {"hosts/action_pair"_i18n, link->getHost().hostname}, "",
                        [link] { AddHostTab::connectHost(link->getHost()); }, nullptr, plain(link->getError())});
    } else if (!link->appsKnown()) {
        rows.push_back({"retry", {"app_list/retry"_i18n, link->getHost().hostname}, "",
                        [link] { link->refresh(); }, nullptr, plain(link->getError())});
    } else {
        const int running = link->getState() == HostState::RUNNING ? link->getRunningApp().app_id : 0;
        const Host& host = link->getHost();
        AppInfoList apps = link->getApps();
        const auto score = [&](const AppInfo& app) {
            return (app.app_id == running ? 2 : 0) + (Settings::instance().is_favorite(host, app.app_id) ? 1 : 0);
        };
        std::stable_sort(apps.begin(), apps.end(),
                         [&](const AppInfo& l, const AppInfo& r) { return score(l) > score(r); });
        for (const AppInfo& app : apps) {
            // The PC runs one game at a time.
            const bool blocked = running != 0 && app.app_id != running;
            std::string sub = app.app_id == running ? "app_list/running_now"_i18n
                              : blocked             ? "app_list/another_running"_i18n
                                                    : "";
            if (Settings::instance().is_favorite(host, app.app_id) && !blocked)
                sub += (sub.empty() ? "" : "  ·  ") + "app_list/favorite"_i18n;
            if (sub.empty())
                sub = link->online() ? "app_list/ready"_i18n : "hosts/status_fetching"_i18n;
            rows.push_back({gameKey(app), {app.name, sub, "", blocked},
                            app.app_id == running ? "hosts/action_resume"_i18n : "emu/play"_i18n,
                            [link, app] { link->play(app); }, nullptr,
                            [link, app] { return gameInfo(*link, app); }});
        }
        if (rows.empty())
            rows.push_back({"steam", {"hosts/steam_import"_i18n, link->infoText()}, "",
                            [link] { link->importSteamGames(); }, nullptr, plain("")});
    }
    const std::string pc = PcGames::keyOf(link->getHost());
    if (pc != shownPc) {
        shownPc = pc;
        browsed = remembered = false;
    }
    updating = true;
    setItems(std::move(rows));
    // The list was there before the PC said what it runs.
    if (remembered && !browsed && link->getState() == HostState::RUNNING)
        select(gameKey(link->getRunningApp()));
    updating = false;
    remembered = link->appsRemembered();
    applyActions();
    // Its cover could not be asked for before the PC answered.
    if (link->online())
        onSettled();
}

// MARK: - HostsView

HostsView::HostsView(PcShelf& shelf) : shelf(shelf) {
    registerAction("hosts/options"_i18n, BUTTON_START, [this](View*) {
        openOptions();
        return true;
    });
    onMove = [this] { setActionAvailable(BUTTON_START, index() < this->shelf.all().size()); };
    fill();
}

void HostsView::fill() {
    std::vector<RoomItem> rows;
    const auto& links = shelf.all();
    for (size_t i = 0; i < links.size(); i++) {
        const std::shared_ptr<HostLink> link = links[i];
        const HostState state = link->getState();
        RoomItem item;
        item.key = "pc:" + std::to_string(i);
        item.row = {link->getHost().hostname, link->statusText()};
        if (state == HostState::ASLEEP) {
            item.hint = "hosts/wake"_i18n;
            item.pick = [link] { link->wake(); };
        } else if (state == HostState::UNREACHABLE) {
            item.hint = "hosts/action_retry"_i18n;
            item.pick = [link] { link->refresh(); };
        } else if (link->online() && !link->isPaired()) {
            item.hint = "hosts/action_pair"_i18n;
            item.pick = [link] { AddHostTab::connectHost(link->getHost()); };
        } else {
            item.hint = "hosts/library"_i18n;
            item.pick = [this, i] {
                shelf.choose(i);
                HomeView::closeHosts();
            };
        }
        item.info = [link] {
            RoomInfo info;
            if (link->getState() == HostState::RUNNING && !link->getRunningApp().name.empty())
                info = gameInfo(*link, link->getRunningApp());
            else if (const std::string picture = link->picture(); !picture.empty())
                info.cover = picture;
            else if (link->appsKnown())
                info.big = std::to_string(link->getApps().size());
            else
                info.placeholder = link->getHost().hostname;
            info.facts = link->infoText();
            info.text = link->statusText() + "\n" + link->address();
            return info;
        };
        rows.push_back(std::move(item));
    }
    rows.push_back(addPcItem(this));
    setItems(std::move(rows));
}

void HostsView::openOptions() {
    const size_t at = index();
    if (at >= shelf.all().size())
        return;
    const std::shared_ptr<HostLink> link = shelf.all()[at];
    std::vector<OptionsSheet::Item> items;
    const auto add = [&](const std::string& label, std::function<void()> action, const std::string& sub = "") {
        items.push_back({label, std::move(action), sub});
    };
    if (link->getState() == HostState::RUNNING) {
        add(brls::getStr("home/host_resume", link->getRunningApp().name.empty() ? "hosts/running_unknown"_i18n
                                                                                : link->getRunningApp().name),
            [link] { link->resumeRunningApp(); });
        add("home/host_quit"_i18n, [link] { link->quitRunningApp(); });
    }
    if (link->getState() == HostState::ASLEEP)
        add("hosts/action_wake"_i18n, [link] { link->wake(); });
    if (link->getState() == HostState::UNREACHABLE)
        add("hosts/action_retry"_i18n, [link] { link->refresh(); });
    if (link->online() && !link->isPaired())
        add("hosts/action_pair"_i18n, [link] { AddHostTab::connectHost(link->getHost()); });
    if (link->online() && link->isPaired()) {
        add("hosts/steam_import"_i18n, [link] { link->importSteamGames(); });
        add("capacity/action"_i18n, [link] { link->openCapacityTest(); });
    }
    const bool adapts = Settings::instance().hosts()[at].adaptiveBitrate;
    add("hosts/adaptive_bitrate"_i18n,
        [link, adapts] {
            Settings::instance().set_adaptive_bitrate(link->getHost(), !adapts);
            brls::Application::notify(adapts ? "hosts/adaptive_bitrate_off"_i18n : "hosts/adaptive_bitrate_on"_i18n);
        },
        adapts ? "hints/on"_i18n : "hints/off"_i18n);
    add("host/stream"_i18n, [this, link] { HomeView::presentWithHeader(this, new SettingsView(link->getHost())); });
    add("host/rename"_i18n, [link] { link->rename(); });
    add("host/edit_connection"_i18n, [link] { link->editConnection(); });
    add("home/host_remove"_i18n, [link] { link->remove(); });
    OptionsSheet::open(link->getHost().hostname, std::move(items));
}
