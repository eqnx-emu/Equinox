//
//  switch_view.cpp
//  Equinox
//

#include "switch_view.hpp"

#if defined(EQX_EMU_UI)

#include "Settings.hpp"
#include "download_service.hpp"
#include "transfers.hpp"
#include "emu/Library.hpp"
#include "helper.hpp"

#include <algorithm>
#include <ctime>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr size_t kBatch = 8;
constexpr long kClosingMs = 15000;

// The publisher of a shortcut made by Equinox: see shortcutTo.
bool isForwarder(const switchgames::Game& game) {
    if ((game.id >> 56) != 0x05)
        return false;
    if (game.publisher == "Port")
        return true;
    for (const emu::Console& console : emu::consoles())
        if (game.publisher == console.name)
            return true;
    const auto& hosts = Settings::instance().hosts();
    return std::any_of(hosts.begin(), hosts.end(), [&game](const Host& host) {
        return game.publisher == (host.hostname.empty() ? "Moonlight" : host.hostname);
    });
}

void launch(uint64_t id) {
    transfers::suspend([id] {
        const std::string key = switchGameKey(id);
        const int64_t before = Settings::instance().last_played("switch", key);
        const auto played = [key](int64_t when) {
            Settings::instance().set_last_played("switch", key, when);
            Settings::instance().save();
        };
        // First: opening it closes Equinox.
        played((int64_t)std::time(nullptr));
        if (!switchgames::open(id)) {
            played(before);
            transfers::resumeAll();
            showError("switch/cannot_open"_i18n);
            return;
        }
        // Still here: the player said no to closing another game.
        brls::delay(kClosingMs, [played, before] {
            played(before);
            transfers::resumeAll();
        });
    });
}
} // namespace

// The game card may have gone in or out since the list was read.
void openSwitchGame(uint64_t id, const std::string& title, std::shared_ptr<bool> alive,
                    std::function<void(bool here)> asked) {
    static bool asking = false; // pressed again before the console answered
    if (asking)
        return;
    asking = true;
    brls::async([id, title, alive, asked] {
        const bool here = switchgames::isPlayable(id);
        brls::sync([id, title, alive, asked, here] {
            asking = false;
            if (!*alive)
                return;
            asked(here);
            if (!here) {
                showAlert("switch/missing_text"_i18n);
                return;
            }
            auto* confirm = new Dialog(brls::getStr("switch/open_message", title));
            confirm->addButton("common/cancel"_i18n, [] {});
            confirm->addButton("home/open"_i18n, [id] { launch(id); });
            confirm->open();
        });
    });
}

SwitchView::SwitchView() {
    const auto page = [this](int direction) {
        return [this, direction](View*) { return pageTurned(turnPage(direction)); };
    };
    registerAction("", BUTTON_NAV_LEFT, page(-1), true, true, SOUND_NONE);
    registerAction("library/list/page"_i18n, BUTTON_NAV_RIGHT, page(1), false, true, SOUND_NONE);
    registerAction("app_list/star"_i18n, BUTTON_Y, [this](View*) {
        for (const auto& [id, game] : games)
            if (std::to_string(id) == selected())
                Settings::instance().toggle_switch_favorite({id, game.title});
        fill();
        return true;
    });
    onMove = [this] { applyActions(); };
    load();
}

void SwitchView::load() {
    if (loading)
        return;
    loading = true;
    if (state == State::Failed)
        state = State::Reading;
    fill();
    std::shared_ptr<bool> token = alive;
    brls::async([this, token] {
        auto ids = switchgames::list();
        brls::sync([this, token, ids = std::move(ids)] {
            if (!*token)
                return;
            if (ids) {
                readNext(*ids, 0);
                return;
            }
            loading = false;
            state = State::Failed;
            fill();
        });
    });
}

// A few at a time: the covers of other rooms wait in the same queue.
void SwitchView::readNext(std::vector<uint64_t> ids, size_t from) {
    if (from >= ids.size()) {
        for (auto game = games.begin(); game != games.end();)
            game = std::find(ids.begin(), ids.end(), game->first) == ids.end() ? games.erase(game) : std::next(game);
        loading = false;
        state = State::Ready;
        fill();
        return;
    }
    if (state == State::Reading) {
        top = brls::getStr("library/list/count_filtered", from, ids.size());
    }
    std::vector<switchgames::Game> batch;
    for (size_t i = from; i < std::min(from + kBatch, ids.size()); i++) {
        const auto known = games.find(ids[i]);
        batch.push_back(known == games.end() ? switchgames::Game{} : known->second);
        batch.back().id = ids[i];
    }
    std::shared_ptr<bool> token = alive;
    brls::async([this, token, ids = std::move(ids), from, batch = std::move(batch)]() mutable {
        for (switchgames::Game& game : batch)
            if (game.title.empty())
                game = switchgames::read(game.id);
            else
                game.here = switchgames::isHere(game.id);
        brls::sync([this, token, ids = std::move(ids), from, batch = std::move(batch)] {
            if (!*token)
                return;
            for (const switchgames::Game& game : batch)
                games[game.id] = game;
            readNext(ids, from + kBatch);
        });
    });
}

void SwitchView::fill() {
    setActionAvailable(BUTTON_NAV_RIGHT, state == State::Ready && !games.empty());
    if (state != State::Ready) {
        const bool failed = state == State::Failed;
        RoomItem item;
        item.key = "state";
        item.row.title = failed ? "app_list/retry"_i18n : "switch/loading"_i18n;
        item.row.off = !failed;
        if (failed) {
            top.clear();
            item.hint = "app_list/retry"_i18n;
            item.pick = [this] { load(); };
        }
        item.info = [failed] {
            RoomInfo info;
            info.text = failed ? "switch/failed"_i18n : "";
            return info;
        };
        setItems({item});
        return;
    }

    std::vector<std::pair<std::string, const switchgames::Game*>> found;
    for (const auto& [id, game] : games)
        if (!isForwarder(game))
            found.emplace_back(emu::foldForSearch(game.title), &game);
    std::sort(found.begin(), found.end());
    top = found.size() == 1 ? "library/list/count_one"_i18n : brls::getStr("library/list/count_many", found.size());

    std::vector<RoomItem> rows;
    for (const auto& [name, at] : found) {
        const switchgames::Game game = *at;
        RoomItem item;
        item.key = std::to_string(game.id);
        item.row.title = game.title;
        item.row.sub = game.here ? "" : "switch/missing"_i18n;
        if (Settings::instance().is_switch_favorite(game.id))
            item.row.sub += (item.row.sub.empty() ? "" : "  ·  ") + "app_list/favorite"_i18n;
        item.hint = "home/open"_i18n;
        item.pick = [this, game] {
            openSwitchGame(game.id, game.title, alive, [this, id = game.id](bool here) {
                const auto known = games.find(id);
                if (known != games.end() && known->second.here != here) {
                    known->second.here = here;
                    fill();
                }
            });
        };
        item.info = [game] {
            RoomInfo info;
            info.cover = "switch:" + std::to_string(game.id);
            info.readCover = [id = game.id] { return switchgames::icon(id); };
            info.facts = game.publisher + (game.publisher.empty() || game.version.empty() ? "" : "  ·  ") + game.version;
            const std::string time = playTimeText(game.seconds);
            if (!time.empty())
                info.facts += (info.facts.empty() ? "" : "  ·  ") + time;
            info.text = game.here ? "" : "switch/missing_text"_i18n;
            return info;
        };
        rows.push_back(std::move(item));
    }
    if (rows.empty()) {
        top.clear();
        RoomItem item;
        item.key = "state";
        item.row.title = "switch/empty"_i18n;
        item.row.off = true;
        item.info = [] {
            RoomInfo info;
            info.text = "switch/empty_text"_i18n;
            return info;
        };
        rows.push_back(std::move(item));
    }
    setItems(std::move(rows));
}

void SwitchView::applyActions() {
    const auto game = std::find_if(games.begin(), games.end(),
                                   [this](const auto& g) { return std::to_string(g.first) == selected(); });
    const bool favorite = game != games.end() && Settings::instance().is_switch_favorite(game->first);
    updateActionHint(BUTTON_Y, favorite ? "app_list/unstar"_i18n : "app_list/star"_i18n);
    setActionAvailable(BUTTON_Y, game != games.end());
}

#endif // EQX_EMU_UI
