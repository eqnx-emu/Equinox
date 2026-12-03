//
//  favorites_view.cpp
//  Equinox
//

#include "favorites_view.hpp"

#include "forwarder_maker.hpp"
#include "helper.hpp"
#include "host_link.hpp"
#include "pc_game_info.hpp"

#if defined(EQX_EMU_UI)
#include "console_shelf_view.hpp"
#include "emu/Library.hpp"
#include "emu/PathUtf8.hpp"

#include <filesystem>
#include <system_error>
#endif

#include <algorithm>
#include <cstdlib>

using namespace brls;
using namespace brls::literals;

namespace {

std::string pcKey(const Host& host, const App& app) {
    return "pc|" + host.mac + "|" + host.hostname + "|" + std::to_string(app.app_id);
}

std::string consoleKey(const std::string& console, const std::string& romFile) {
    return "rom|" + console + "|" + romFile;
}

// The game of a PC that the key names.
bool findPcGame(const std::string& key, Host& host, App& app) {
    for (const Host& h : Settings::instance().hosts())
        for (const App& candidate : h.favorites)
            if (pcKey(h, candidate) == key) {
                host = h;
                app = candidate;
                return true;
            }
    return false;
}

} // namespace

FavoritesView::FavoritesView() {
    registerAction("app_list/unstar"_i18n, BUTTON_Y, [this](View*) {
        unstar();
        return true;
    });
    registerAction("favorites/change_filter"_i18n, BUTTON_NAV_RIGHT, [this](View*) {
        step(1);
        return true;
    });
    registerAction("", BUTTON_NAV_LEFT, [this](View*) {
        step(-1);
        return true;
    }, true);
#if defined(PLATFORM_SWITCH)
    registerAction("forwarder/make"_i18n, BUTTON_X, [this](View*) {
        makeShortcut();
        return true;
    });
#endif
    onMove = [this] {
        setActionAvailable(BUTTON_X, selected().rfind("pc|", 0) == 0);
        setActionAvailable(BUTTON_Y, selected() != "none");
    };
    onSettled = [this] {
        std::shared_ptr<bool> token = alive;
        const auto changed = [this, token] {
            if (*token)
                refresh();
        };
        Host host;
        App app;
        if (findPcGame(selected(), host, app))
            fetchPcGameInfo(host, AppInfo{app.name, app.app_id}, pcs[host.mac + host.hostname] == Pc::On, changed);
#if defined(EQX_EMU_UI)
        for (const LocalFavorite& f : Settings::instance().local_favorites())
            if (const emu::Console* console = emu::findConsole(f.console))
                if (consoleKey(f.console, f.romFile) == selected())
                    loadConsoleGameInfo(*console, changed);
#endif
    };
    fill();
}

void FavoritesView::readSources() {
    const Source was = filter > 0 && filter <= sources.size() ? sources[filter - 1] : Source{};
    sources.clear();
    const std::vector<Host> hosts = Settings::instance().hosts();
    for (size_t i = 0; i < hosts.size(); i++)
        if (std::any_of(hosts[i].favorites.begin(), hosts[i].favorites.end(),
                        [](const App& app) { return !isHiddenApp(app.name); }))
            sources.push_back({(int)i, "", hosts[i].hostname});
#if defined(EQX_EMU_UI)
    const auto& local = Settings::instance().local_favorites();
    for (const emu::Console& console : emu::consoles())
        if (std::any_of(local.begin(), local.end(),
                        [&](const LocalFavorite& f) { return f.console == console.slug; }))
            sources.push_back({-1, console.slug, console.name});
#endif
    filter = 0;
    for (size_t i = 0; i < sources.size(); i++)
        if (sources[i].name == was.name && sources[i].console == was.console)
            filter = i + 1;
}

void FavoritesView::step(int direction) {
    const size_t count = sources.size() + 1;
    filter = (filter + count + direction) % count;
    fill();
}

void FavoritesView::showHost(int hostIndex) {
    filter = 0;
    readSources();
    for (size_t i = 0; i < sources.size(); i++)
        if (sources[i].host == hostIndex)
            filter = i + 1;
    fill();
}

void FavoritesView::resume(const emu::ResumeToken& token) {
    readSources();
    if (token.filter > 0 && token.filter <= (int)sources.size() &&
        sources[token.filter - 1].console == token.console)
        filter = token.filter;
    fill();
    select(consoleKey(token.console, token.romFile));
}

void FavoritesView::fill() {
    readSources();
    std::vector<RoomItem> rows;
    const Source only = filter > 0 ? sources[filter - 1] : Source{};
    for (const Source& source : sources) {
        if (filter > 0 && (source.host != only.host || source.console != only.console))
            continue;
        if (source.host >= 0)
            addPcGames(rows, source.host);
#if defined(EQX_EMU_UI)
        else if (const emu::Console* console = emu::findConsole(source.console))
            addConsoleGames(rows, *console);
#endif
    }
    top = filter > 0 ? only.name : "favorites/all"_i18n;
    if (rows.empty()) {
        top = "";
        rows.push_back({"none", {"home/fav_empty"_i18n, "home/fav_empty_detail"_i18n, "", true}});
    }
    setItems(std::move(rows));
    setActionAvailable(BUTTON_NAV_RIGHT, sources.size() > 1);
    setActionAvailable(BUTTON_NAV_LEFT, sources.size() > 1);
}

void FavoritesView::addPcGames(std::vector<RoomItem>& rows, int hostIndex) {
    const Host host = Settings::instance().hosts()[hostIndex];
    checkHost(host);
    const bool away = pcs[host.mac + host.hostname] == Pc::Away;
    for (const App& app : host.favorites) {
        if (isHiddenApp(app.name))
            continue;
        const AppInfo game{app.name, app.app_id};
        rows.push_back({pcKey(host, app),
                        {app.name, away ? host.hostname + "  ·  " + "hosts/status_asleep"_i18n : host.hostname},
                        "emu/play"_i18n,
                        [this, host, game] { getDetails()->dive([host, game] { HostLink::play(host, game); }); },
                        nullptr,
                        [host, game] {
                            const PcGameInfo known = pcGameInfo(host, game);
                            RoomInfo info;
                            info.cover = known.cover;
                            if (!known.shot.empty())
                                info.shots = {known.shot};
                            info.placeholder = game.name;
                            info.facts = known.facts;
                            info.text = known.text;
                            return info;
                        }});
    }
}

void FavoritesView::checkHost(const Host& host) {
    const std::string key = host.mac + host.hostname;
    if (!pcs.emplace(key, Pc::Asking).second)
        return;
    std::shared_ptr<bool> token = alive;
    GameStreamClient::instance().connect(host, [this, token, key](const GSResult<SERVER_DATA>& result) {
        if (!*token)
            return;
        pcs[key] = result.isSuccess() ? Pc::On : Pc::Away;
        fill();
        if (onSettled)
            onSettled();
    });
}

void FavoritesView::addConsoleGames(std::vector<RoomItem>& rows, const emu::Console& console) {
#if defined(EQX_EMU_UI)
    const emu::ConsolePaths paths = emu::pathsFor(console);
    for (const LocalFavorite& favorite : Settings::instance().local_favorites()) {
        if (favorite.console != console.slug)
            continue;
        emu::RomEntry rom;
        rom.path = paths.roms + "/" + favorite.romFile;
        rom.fileName = favorite.romFile;
        rom.title = favorite.title;
        std::error_code ec;
        const bool missing = !std::filesystem::is_regular_file(emu::fromUtf8(rom.path), ec);
        const emu::Console* target = &console;
        rows.push_back({consoleKey(console.slug, rom.fileName),
                        {emu::displayName(rom.title), missing ? console.name + "  ·  " + "favorites/rom_gone"_i18n : console.name, "",
                         missing},
                        "emu/play"_i18n,
                        // Launching closes the app: once the press is handled.
                        [this, target, rom] {
                            std::shared_ptr<bool> token = alive;
                            brls::sync([this, token, target, rom] {
                                if (*token)
                                    play(*target, rom);
                            });
                        },
                        nullptr, [target, rom] { return consoleGameInfo(*target, rom); }});
    }
#endif
}

void FavoritesView::play(const emu::Console& console, const emu::RomEntry& rom) {
#if defined(EQX_EMU_UI)
    if (launching)
        return;
    launching = true;
    std::shared_ptr<bool> token = alive;
    const emu::Console* target = &console;
    getDetails()->dive([this, token, target, rom] {
        if (!*token)
            return;
        launchWhenCoversIdle(*target, rom, emu::Origin::Favorites, (int)filter, token, [this, token] {
            if (!*token)
                return;
            launching = false;
            getDetails()->back();
            // The game may have been deleted since the room was filled.
            fill();
        });
    });
#endif
}

void FavoritesView::unstar() {
    Host host;
    App app;
    if (findPcGame(selected(), host, app)) {
        Settings::instance().remove_favorite(host, app.app_id);
        fill();
        return;
    }
    for (const LocalFavorite& favorite : Settings::instance().local_favorites())
        if (consoleKey(favorite.console, favorite.romFile) == selected()) {
            const LocalFavorite gone = favorite;
            Settings::instance().toggle_local_favorite(gone);
            fill();
            return;
        }
}

void FavoritesView::makeShortcut() {
#if defined(PLATFORM_SWITCH)
    Host host;
    App app;
    if (!findPcGame(selected(), host, app))
        return;
    // Building and installing takes a few seconds: off the UI thread.
    Dialog* loader = createLoadingDialog("forwarder/making"_i18n);
    loader->open();
    brls::async([host, app, loader] {
        const int rc = makeForwarder(host, app, false);
        brls::sync([rc, loader] {
            loader->close([rc] {
                showAlert(rc == EXIT_SUCCESS ? "forwarder/installed"_i18n
                                             : brls::getStr("forwarder/install_failed", rc));
            });
        });
    });
#endif
}
