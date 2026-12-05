//
//  favorites_wall.cpp
//  Equinox
//

#include "MoonlightSession.hpp"
#include "favorites_wall.hpp"

#include "BoxArtManager.hpp"
#include "PcGames.hpp"
#include "forwarder_maker.hpp"
#include "helper.hpp"
#include "look.hpp"
#include "pc_game_info.hpp"

#if defined(EQX_EMU_UI)
#include "console_shelf_view.hpp"
#include "download_service.hpp"
#include "emu/CoverName.hpp"
#include "emu/CoverStore.hpp"
#include "emu/Library.hpp"
#include "emu/PathUtf8.hpp"
#include "emulators.hpp"
#include "switch_view.hpp"

#include <filesystem>
#include <system_error>
#endif

#include <algorithm>
#include <cmath>
#include <ctime>

using namespace brls;
using namespace brls::literals;

namespace {

// Places in the room, in its 1280x720 space.
constexpr float kLeft = 64, kRight = 1216, kRow = kRight - kLeft;
constexpr float kNameWidth = 520, kNameBase = 236, kAboutSize = 24;
constexpr float kPictureLeft = 616, kPictureTop = 112, kPictureWidth = 600, kPictureHeight = 250;
constexpr float kBase = 570; // the covers stand here
constexpr float kCoverWidth = 230, kCoverHeight = 150, kCardWidth = 104, kGap = 26, kGrow = 0.14f;
constexpr float kPeek = 90; // of the game before or after the selected one
constexpr float kBadge = 26, kBadgeText = 18, kOutline = 5;
constexpr float kRowTop = kBase - kCoverHeight * (1 + kGrow) - kOutline;
constexpr Time kSettleUsec = 160000;
constexpr size_t kRecent = 12;

// What the selected cover needs besides its width.
float extraOf(float width) { return width * kGrow + 2 * kOutline; }

std::string pcKey(const Host& host, int appId) { return "pc|" + host.hostname + "|" + PcGames::keyOf(host, appId); }

std::string switchKey(uint64_t id) { return "switch|" + std::to_string(id); }

std::string consoleKey(const std::string& console, const std::string& romFile) {
    return "rom|" + console + "|" + romFile;
}

} // namespace

FavoritesWall::FavoritesWall(PcShelf& pcs) : pcs(pcs) {
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    const auto move = [this](ControllerButton button, std::function<bool()> go) {
        registerAction("", button, [go](View*) { return go(); }, true, true, SOUND_FOCUS_CHANGE);
    };
    move(BUTTON_NAV_LEFT, [this] { return step(-1); });
    move(BUTTON_NAV_RIGHT, [this] { return step(1); });
    move(BUTTON_NAV_UP, [this] { return turnPage(-1); });
    move(BUTTON_NAV_DOWN, [this] { return turnPage(1); });
    registerClickAction([this](View*) {
        pick();
        return true;
    });
    registerAction("app_list/unstar"_i18n, BUTTON_Y, [this](View*) {
        toggleStar();
        return true;
    });
#if defined(EQX_EMU_UI)
    registerAction("forwarder/make"_i18n, BUTTON_X, [this](View*) {
        const Tile& tile = *selected();
        makeShortcut(tile.console ? shortcutTo(*tile.console, tile.rom)
                                  : shortcutTo(tile.host, App{tile.app.name, tile.app.app_id}));
        return true;
    });
#endif

    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            tap(status.position.x, status.position.y);
    }));
    // Over the covers a drag is theirs; elsewhere it changes rooms.
    auto* row = new Box();
    row->setPositionType(PositionType::ABSOLUTE);
    row->setPositionTop(kRowTop);
    row->setPositionLeft(0);
    row->setWidth(look::kWidth);
    row->setHeight(look::kFloor - kRowTop);
    row->addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) { drag(status); }, PanAxis::HORIZONTAL));
    addView(row);

#if defined(EQX_EMU_UI)
    downloads = DownloadService::instance().subscribe([this](const DlEvent& event) {
        if (event.state == emu::DlState::Done && event.result == emu::DlResult::Done)
            for (const auto& tile : tiles)
                if (tile->console && emu::coverId(tile->console->slug, tile->rom.title) == event.id)
                    tile->cover = Tile::Cover::Unread;
    });
#endif
    lookAgain();
}

FavoritesWall::~FavoritesWall() {
    *alive = false;
    if (picture.texture > 0)
        nvgDeleteImage(Application::getNVGContext(), picture.texture);
#if defined(EQX_EMU_UI)
    DownloadService::instance().unsubscribe(downloads);
#endif
}

// MARK: - The games

std::vector<FavoritesWall::Game> FavoritesWall::favorites() const {
    std::vector<Game> games;
    for (const Host& host : Settings::instance().hosts())
        for (const App& app : host.favorites)
            if (!isHiddenApp(app.name))
                games.push_back({pcKey(host, app.app_id), app.name, From::Pc, host, AppInfo{app.name, app.app_id}});
#if defined(EQX_EMU_UI)
    for (const SwitchFavorite& favorite : Settings::instance().switch_favorites()) {
        Game& game = games.emplace_back();
        game.key = switchKey(favorite.id);
        game.title = favorite.title;
        game.from = From::Switch;
        game.id = favorite.id;
    }
    for (const emu::Console& console : emu::consoles())
        for (const LocalFavorite& favorite : Settings::instance().local_favorites()) {
            if (favorite.console != console.slug)
                continue;
            Game& game = games.emplace_back();
            game.key = consoleKey(console.slug, favorite.romFile);
            game.title = emu::displayName(favorite.title);
            game.from = From::Emulator;
            game.console = &console;
            game.rom = {emu::pathsFor(console).roms + "/" + favorite.romFile, favorite.romFile, favorite.title};
        }
#endif
    return games;
}

// The latest games that are still there.
void FavoritesWall::findRecent() {
    if (searching)
        return;
    std::vector<Game> games;
    for (const auto& link : pcs.all())
        for (const AppInfo& app : link->getApps())
            games.push_back({pcKey(link->getHost(), app.app_id), app.name, From::Pc, link->getHost(), app});
#if defined(EQX_EMU_UI)
    for (const auto& [source, names] : Settings::instance().played()) {
        const emu::Console* console = emu::findConsole(source);
        if (console && !Emulators::installed(*console))
            continue;
        for (const auto& [name, when] : names) {
            const auto id = source == "switch" ? parseSwitchGameKey(name) : std::nullopt;
            if (!console && !id)
                continue;
            Game& game = games.emplace_back();
            game.key = id ? switchKey(*id) : consoleKey(source, name);
            game.from = id ? From::Switch : From::Emulator;
            game.id = id.value_or(0);
            game.console = console;
            if (console) {
                game.rom = emu::romEntryFor(emu::pathsFor(*console).roms, name);
                game.title = emu::displayName(game.rom.title);
            }
        }
    }
#endif
    std::erase_if(games, [this](const Game& game) { return !playedOf(game).ever(); });
    std::vector<Played> played;
    for (const Game& game : games)
        played.push_back(playedOf(game));
    std::vector<Game> sorted;
    for (size_t i : playOrder(played, std::time(nullptr)))
        sorted.push_back(games[i]);

    searching = true;
    reader.async([this, token = alive, sorted] {
        std::vector<Game> found;
        for (Game game : sorted) {
            if (found.size() == kRecent)
                break;
#if defined(EQX_EMU_UI)
            std::error_code ec;
            if (game.console && !std::filesystem::is_regular_file(emu::fromUtf8(game.rom.path), ec))
                continue;
            if (game.from == From::Switch) {
                if (!switchgames::isPlayable(game.id))
                    continue;
                game.title = switchgames::read(game.id).title;
            }
#endif
            found.push_back(game);
        }
        brls::sync([this, token, found] {
            if (!*token)
                return;
            searching = false;
            // Starred or unstarred meanwhile.
            if (!recent && !favorites().empty())
                return;
            recent = found;
            fill(true);
            if (!wanted.empty())
                select("", "");
        });
    });
}

void FavoritesWall::fill(bool inPlace) {
    const std::string was = selected() ? selected()->key : "";
    const std::vector<Game> games = recent ? *recent : favorites();
    std::vector<Played> played;
    for (const Game& game : games)
        played.push_back(playedOf(game));
    std::vector<size_t> order = playOrder(played, std::time(nullptr));
    const auto same = std::find_if(order.begin(), order.end(), [&](size_t i) { return games[i].key == was; });
    inPlace = inPlace && same != order.end();
    if (inPlace) {
        const size_t kept = *same;
        order.erase(same);
        at = std::min(at, order.size());
        order.insert(order.begin() + at, kept);
    } else if (same != order.end()) {
        at = same - order.begin();
    } else {
        at = games.empty() ? 0 : std::min(at, games.size() - 1);
    }

    std::vector<std::unique_ptr<Tile>> old = std::move(tiles);
    tiles.clear();
    for (size_t i : order) {
        const auto found =
            std::find_if(old.begin(), old.end(), [&](const auto& t) { return t && t->key == games[i].key; });
        tiles.push_back(found == old.end() ? std::make_unique<Tile>() : std::move(*found));
        static_cast<Game&>(*tiles.back()) = games[i];
        tiles.back()->played = played[i];
    }
    if (inPlace) {
        applyActions();
        return;
    }
    moveTo(at);
    scroll = goal;
    settled = false;
}

void FavoritesWall::willDisappear(bool resetState) {
    Box::willDisappear(resetState);
    left = true;
}

void FavoritesWall::lookAgain() {
    dive.back();
    // The recent games stay while the user is here, to be starred one by one.
    if (left && !favorites().empty())
        recent.reset();
    left = false;
    if (recent || favorites().empty())
        findRecent();
    fill(false);
    for (const auto& tile : tiles)
        tile->cover = Tile::Cover::Unread;
    picture.asked.clear();
}

void FavoritesWall::pcsChanged() {
    // What a PC has may only be known now.
    if (tiles.empty() && favorites().empty())
        findRecent();
    fill(true);
}

void FavoritesWall::select(const std::string& console, const std::string& romFile) {
    if (!console.empty())
        wanted = consoleKey(console, romFile);
    for (size_t i = 0; i < tiles.size(); i++)
        if (tiles[i]->key == wanted)
            moveTo(i);
    if (!searching)
        wanted.clear();
    scroll = goal;
    settled = false;
}

HostLink* FavoritesWall::linkOf(const Game& game) const {
    for (const auto& link : pcs.all())
        if (link->getHost().mac == game.host.mac && link->getHost().hostname == game.host.hostname)
            return link.get();
    return nullptr;
}

Played FavoritesWall::playedOf(const Game& game) const {
    const Settings& settings = Settings::instance();
    if (game.from == From::Switch)
        return {settings.last_played("switch", switchGameKey(game.id))};
    if (game.from == From::Emulator)
        return {settings.last_played(game.console->slug, game.rom.fileName)};
    const HostLink* link = linkOf(game);
    return {settings.last_played("pc", PcGames::keyOf(game.host, game.app.app_id)),
            link && link->getState() == HostState::RUNNING && link->getRunningApp().app_id == game.app.app_id};
}

bool FavoritesWall::starred(const Game& game) const {
    Settings& settings = Settings::instance();
    return game.from == From::Pc       ? settings.is_favorite(game.host, game.app.app_id)
           : game.from == From::Switch ? settings.is_switch_favorite(game.id)
                                       : settings.is_local_favorite(game.console->slug, game.rom.fileName);
}

std::string FavoritesWall::aboutOf(const Tile& tile) const {
    std::string text = tile.from == From::Pc       ? tile.host.hostname
                       : tile.from == From::Switch ? "Switch"
                                                   : tile.console->name;
    const auto add = [&text](const std::string& part) { text += "  ·  " + part; };
    if (tile.played.running)
        add("home/running"_i18n);
    else if (const auto days = daysSince(tile.played.when, std::time(nullptr)))
        add(*days == 0   ? "home/played_today"_i18n
            : *days == 1 ? "home/played_yesterday"_i18n
                         : brls::getStr("home/played_days", *days));
    if (tile.gone)
        add(tile.from == From::Switch ? "switch/missing"_i18n : "favorites/rom_gone"_i18n);
    const HostLink* link = tile.from == From::Pc ? linkOf(tile) : nullptr;
    if (link && (link->getState() == HostState::ASLEEP || link->getState() == HostState::UNREACHABLE))
        add(link->statusText());
    return text;
}

void FavoritesWall::pick() {
    if (selected()) {
        if (!selected()->gone || selected()->from == From::Switch)
            play(*selected());
    } else if (!searching) {
        onEmpty();
    }
}

void FavoritesWall::play(Tile& tile) {
    // No other picture comes in while this one grows.
    if (picture.key != tile.key) {
        picture.ticket->fetch_add(1);
        picture.asked.clear();
    }
    const auto grows = [this] {
        const Tile* t = selected();
        if (!t)
            return Dive::Picture{};
        const bool large = picture.key == t->key && picture.texture > 0;
        const Rect p = large ? placeOf(picture) : placeOf(*t);
        return Dive::Picture{large ? picture.texture : t->texture, large ? picture.width : t->width,
                             large ? picture.height : t->height,   p.getMinX(),
                             p.getMinY(),                          p.getWidth(),
                             p.getHeight()};
    };
    if (tile.from == From::Pc) {
        // Never the other game that the PC may be running.
        dive.start(grows, [host = tile.host, game = tile.app] { HostLink::play(host, game, true); });
        return;
    }
#if defined(EQX_EMU_UI)
    if (tile.from == From::Switch) {
        openSwitchGame(tile.id, tile.title, alive, [this, key = tile.key](bool here) {
            for (const auto& t : tiles)
                if (t->key == key)
                    t->gone = !here;
        });
        return;
    }
    if (launching)
        return;
    launching = true;
    std::shared_ptr<bool> token = alive;
    // Launching closes the app: once the press is handled.
    brls::sync([this, token, grows, console = tile.console, rom = tile.rom] {
        if (!*token)
            return;
        dive.start(grows, [this, token, console, rom] {
            if (!*token)
                return;
            launchWhenCoversIdle(*console, rom, emu::Origin::Favorites, 0, token, [this, token] {
                if (!*token)
                    return;
                launching = false;
                // The game may have been deleted meanwhile.
                lookAgain();
            });
        });
    });
#endif
}

void FavoritesWall::toggleStar() {
    const Tile& tile = *selected();
    Settings& settings = Settings::instance();
    if (tile.from == From::Switch)
        settings.toggle_switch_favorite({tile.id, tile.title});
    else if (tile.from == From::Emulator)
        settings.toggle_local_favorite({tile.console->slug, tile.rom.fileName, tile.rom.title});
    else if (starred(tile))
        settings.remove_favorite(tile.host, tile.app.app_id);
    else
        settings.add_favorite(tile.host, App{tile.app.name, tile.app.app_id});
    if (recent) {
        applyActions();
        return;
    }
    // The next one takes its place.
    const float place = tile.left;
    tiles.erase(tiles.begin() + at);
    if (tiles.empty()) {
        lookAgain();
        return;
    }
    if (selected())
        selected()->left = place;
    moveTo(std::min(at, tiles.size() - 1));
}

// MARK: - Walking

// Covers of other sizes come in and the order changes: what moves is the rest
// of the row, not the selected game.
void FavoritesWall::layout() {
    const float was = selected() ? selected()->left : 0;
    float next = 0;
    for (const auto& tile : tiles) {
        const float k = tile->width > 0 ? std::min(kCoverWidth / tile->width, kCoverHeight / tile->height) : 0;
        tile->w = k > 0 ? tile->width * k : kCardWidth;
        tile->h = k > 0 ? tile->height * k : kCoverHeight;
        tile->left = next;
        next += tile->w + kGap;
    }
    if (selected()) {
        scroll += selected()->left - was;
        goal += selected()->left - was;
    }
}

float FavoritesWall::lastScroll() const {
    return tiles.empty() ? 0 : std::max(0.0f, tiles.back()->left + tiles.back()->w + extraOf(selected()->w) - kRow);
}

void FavoritesWall::moveTo(size_t index) {
    layout();
    at = index;
    dragging = false;
    settled = true;
    movedAt = getCPUTimeUsec();
    showSelected();
    applyActions();
}

void FavoritesWall::showSelected() {
    if (const Tile* tile = selected()) {
        goal = std::clamp(goal, tile->left + tile->w + extraOf(tile->w) + kPeek - kRow, tile->left - kPeek);
        goal = std::clamp(goal, 0.0f, lastScroll());
    }
}

bool FavoritesWall::step(int games) {
    const size_t next = at + games;
    if (next >= tiles.size())
        return false;
    moveTo(next);
    return true;
}

bool FavoritesWall::turnPage(int direction) {
    if (!selected())
        return false;
    const float aim = selected()->left + direction * kRow;
    size_t next = at;
    for (size_t i = at + direction; i < tiles.size() && (aim - tiles[i]->left) * direction >= 0; i += direction)
        next = i;
    if (next == at)
        return false;
    goal += tiles[next]->left - selected()->left;
    moveTo(next);
    return true;
}

void FavoritesWall::drag(const PanGestureStatus& status) {
    dragging = status.state == GestureState::START || status.state == GestureState::STAY;
    if (tiles.empty() || (!dragging && status.state != GestureState::END))
        return;
    goal = scroll = std::clamp(scroll + status.delta.x, 0.0f, lastScroll());
    speed = 0;
    settled = true;
    if (dragging)
        return;
    // The selected game stays on the screen.
    size_t next = at;
    while (next + 1 < tiles.size() && tiles[next]->left < scroll)
        next++;
    while (next > 0 && tiles[next]->left + tiles[next]->w > scroll + kRow)
        next--;
    if (next != at)
        moveTo(next);
}

void FavoritesWall::tap(float x, float y) {
    Application::giveFocus(this);
    const auto hit = [x, y](const Rect& place) {
        return x >= place.getMinX() && x < place.getMaxX() && y >= place.getMinY() && y < place.getMaxY();
    };
    if (tiles.empty() || hit(placeOf(*selected())) ||
        hit(Rect(getX() + kPictureLeft, getY() + kPictureTop, kPictureWidth, kPictureHeight))) {
        pick();
        return;
    }
    for (size_t i = 0; i < tiles.size(); i++)
        if (hit(placeOf(*tiles[i]))) {
            moveTo(i);
            return;
        }
}

void FavoritesWall::applyActions() {
    const Tile* tile = selected();
    updateActionHint(BUTTON_A, !tile ? "PC" : tile->played.ever() ? "home/continue"_i18n : "emu/play"_i18n);
    if (tile)
        updateActionHint(BUTTON_Y, starred(*tile) ? "app_list/unstar"_i18n : "app_list/star"_i18n);
    setActionAvailable(BUTTON_A, !tile || !tile->gone || tile->from == From::Switch);
    setActionAvailable(BUTTON_Y, tile);
    setActionAvailable(BUTTON_X, tile && !tile->gone && tile->from != From::Switch);
    Application::getGlobalHintsUpdateEvent()->fire();
}

// MARK: - Pictures

void FavoritesWall::Tile::drop() {
    ticket->fetch_add(1);
    if (texture > 0)
        nvgDeleteImage(Application::getNVGContext(), texture);
    texture = 0;
    cover = Cover::Unread;
}

// Only the covers on the screen and the ones next to it are kept.
void FavoritesWall::loadCovers() {
    for (const auto& tile : tiles) {
        const float x = tile->left - scroll;
        if (x < -look::kWidth || x > 2 * look::kWidth) {
            if (tile->cover == Tile::Cover::Reading || tile->texture > 0)
                tile->drop();
        } else if (tile->cover == Tile::Cover::Unread) {
            read(*tile);
        } else if (tile->cover == Tile::Cover::None && !tile->asked) {
            ask(*tile);
        }
    }
}

void FavoritesWall::read(Tile& tile) {
    tile.cover = Tile::Cover::Reading;
    const unsigned wanted = tile.ticket->fetch_add(1) + 1;
    const int height = (int)(kCoverHeight * (1 + kGrow) * Application::windowScale);
    std::string path;
    const emu::Console* console = tile.console;
    const bool installed = tile.from == From::Switch;
    if (tile.from == From::Pc)
        path = BoxArtManager::get_texture_path(tile.host, tile.app.app_id);
#if defined(EQX_EMU_UI)
    else if (console)
        path = emu::coverPath(emu::pathsFor(*console), tile.rom.title);
#endif
    reader.async([this, target = &tile, ticket = tile.ticket, wanted, height, path, installed, id = tile.id, console,
                  rom = tile.rom] {
        if (ticket->load() != wanted)
            return;
        DecodedImage image;
        bool gone = false, missed = false;
        if (!installed)
            image = decodeImageFile(path, 1, height);
#if defined(EQX_EMU_UI)
        if (installed) {
            image = decodeImageData(switchgames::icon(id), 1, height);
            gone = !switchgames::isPlayable(id);
        }
        if (console) {
            std::error_code ec;
            gone = !std::filesystem::is_regular_file(emu::fromUtf8(rom.path), ec);
            missed = !image.pixels && emu::coverMissed(emu::pathsFor(*console), rom.title,
                                                       DownloadService::instance().coverVersion());
        }
#endif
        // The ticket moves on before the tile goes away.
        brls::sync([this, target, ticket, wanted, image, gone, missed] {
            if (ticket->load() != wanted)
                return;
            NVGcontext* vg = Application::getNVGContext();
            if (target->texture > 0)
                nvgDeleteImage(vg, target->texture);
            target->texture =
                image.pixels ? nvgCreateImageRGBA(vg, image.width, image.height, 0, image.pixels.get()) : 0;
            target->width = image.pixels ? image.width : 0;
            target->height = image.pixels ? image.height : 0;
            target->gone = gone;
            target->asked = target->asked || missed;
            target->cover = target->texture > 0 ? Tile::Cover::Shown : Tile::Cover::None;
            if (target != selected())
                return;
            applyActions();
            // The cover came after the picture was asked for.
            if (target->texture > 0 && picture.key == target->key && picture.texture <= 0)
                picture.asked.clear();
        });
    });
}

void FavoritesWall::ask(Tile& tile) {
    if (tile.from == From::Switch)
        return;
    if (tile.console) {
        tile.asked = true;
#if defined(EQX_EMU_UI)
        DownloadService::instance().submit(
            emu::coverTask(*tile.console, tile.rom.title, "", emu::DlPriority::Visible));
#endif
        return;
    }
    const HostLink* link = linkOf(tile);
    if (!link || !link->online())
        return;
    tile.asked = true;
    std::shared_ptr<bool> token = alive;
    fetchPcCover(tile.host, tile.app, [this, token, key = tile.key] {
        if (!*token)
            return;
        for (const auto& t : tiles)
            if (t->key == key)
                t->cover = Tile::Cover::Unread;
    });
}

// A screenshot, or the cover. The old picture stays until the new one is ready.
void FavoritesWall::loadPicture() {
    const Tile* tile = selected();
    if (!tile || picture.asked == tile->key || dive.on() || getCPUTimeUsec() - movedAt < kSettleUsec)
        return;
    picture.asked = tile->key;
    const unsigned wanted = picture.ticket->fetch_add(1) + 1;
    const int width = (int)(kPictureWidth * Application::windowScale);
    const int height = (int)(kPictureHeight * Application::windowScale);
    const PcGameInfo info = tile->from == From::Pc ? pcGameInfo(tile->host, tile->app) : PcGameInfo{};
    painter.async([this, token = alive, ticket = picture.ticket, wanted, width, height, info,
                   game = static_cast<const Game&>(*tile)] {
        if (ticket->load() != wanted)
            return;
        std::vector<std::string> shots{info.shot};
        std::string cover = info.cover;
        DecodedImage image;
#if defined(EQX_EMU_UI)
        if (game.console) {
            const emu::ConsolePaths paths = emu::pathsFor(*game.console);
            shots = {emu::thumbPath(paths, emu::ThumbKind::Snap, game.rom.title),
                     emu::thumbPath(paths, emu::ThumbKind::Title, game.rom.title)};
            cover = emu::coverPath(paths, game.rom.title);
        }
#endif
        for (const std::string& shot : shots)
            if (!image.pixels && !shot.empty())
                image = decodeImageFile(shot, width, height);
        const bool pixels = game.console && image.pixels;
        const bool whole = game.console || !image.pixels;
#if defined(EQX_EMU_UI)
        if (game.from == From::Switch)
            image = decodeImageData(switchgames::icon(game.id), 1, height);
#endif
        if (!image.pixels && !cover.empty())
            image = decodeImageFile(cover, 1, height);
        brls::sync([this, token, ticket, wanted, image, pixels, whole, game] {
            if (!*token || ticket->load() != wanted)
                return;
            NVGcontext* vg = Application::getNVGContext();
            if (picture.texture > 0)
                nvgDeleteImage(vg, picture.texture);
            const int flags = pixels ? NVG_IMAGE_NEAREST : 0;
            picture.texture =
                image.pixels ? nvgCreateImageRGBA(vg, image.width, image.height, flags, image.pixels.get()) : 0;
            picture.width = image.width;
            picture.height = image.height;
            picture.whole = whole;
            picture.key = game.key;
            picture.title = game.title;
            picture.from = game.from;
        });
    });
}

// MARK: - Drawing

Rect FavoritesWall::placeOf(const Tile& tile) {
    const float grown = 1 + kGrow * tile.big, w = tile.w * grown, h = tile.h * grown;
    return Rect(getX() + kLeft + tile.left + tile.pushed - scroll, getY() + kBase - h, w, h);
}

Rect FavoritesWall::placeOf(const Picture& shown) {
    const float left = getX() + kPictureLeft, top = getY() + kPictureTop;
    if (!shown.whole)
        return Rect(left, top, kPictureWidth, kPictureHeight);
    const float k = std::min(kPictureWidth / shown.width, kPictureHeight / shown.height);
    const float w = shown.width * k, h = shown.height * k;
    return Rect(left + (kPictureWidth - w) / 2, top + (kPictureHeight - h) / 2, w, h);
}

// As big as it fits, growing upwards: what is under it never moves.
void FavoritesWall::drawName(NVGcontext* vg, const Tile& tile, float x, float y) {
    const NVGcolor ink = a(look::colorsOf(look::current()).ink);
    const float lone = std::min(88.0f, 88 * kNameWidth / look::measure(vg, tile.title, 88, look::titleFont()));
    const size_t most = lone >= 62 ? 1 : lone >= 37 ? 2 : 3;
    const float size = most == 1 ? std::floor(lone) : most == 2 ? 66 : 50;
    const std::vector<std::string> lines =
        most == 1 ? std::vector<std::string>{tile.title}
                  : look::wrapped(vg, tile.title, size, look::titleFont(), kNameWidth, most);
    for (size_t i = 0; i < lines.size(); i++)
        look::text(vg, lines[i], x + kLeft, y + kNameBase - (lines.size() - 1 - i) * size * 0.95f, size,
                   look::titleFont(), ink);
    const std::vector<std::string> about =
        look::wrapped(vg, aboutOf(tile), kAboutSize, look::textFont(), kNameWidth, 2);
    for (size_t i = 0; i < about.size(); i++)
        look::text(vg, about[i], x + kLeft + 2, y + kNameBase + 42 + i * 32, kAboutSize, look::textFont(), ink);
}

void FavoritesWall::drawPicture(NVGcontext* vg) {
    const float x = getX() + kPictureLeft, y = getY() + kPictureTop;
    if (picture.key.empty()) {
        look::rect(vg, x, y, kPictureWidth, kPictureHeight, a(look::colorsOf(look::current()).floor));
        return;
    }
    const look::Colors own = look::colorsOf(picture.from == From::Pc       ? "pc"
                                            : picture.from == From::Switch ? "switch"
                                                                           : "emulators");
    if (picture.texture > 0) {
        if (picture.whole) {
            look::picture(vg, picture.texture, picture.width, picture.height, x, y, kPictureWidth, kPictureHeight,
                          getAlpha());
            look::rect(vg, x, y, kPictureWidth, kPictureHeight, a(nvgRGBA(10, 9, 16, 150)));
        }
        const Rect p = placeOf(picture);
        look::picture(vg, picture.texture, picture.width, picture.height, p.getMinX(), p.getMinY(), p.getWidth(),
                      p.getHeight(), getAlpha());
        return;
    }
    look::rect(vg, x, y, kPictureWidth, kPictureHeight, a(own.wall));
    const float size = 64;
    const std::vector<std::string> lines =
        look::wrapped(vg, picture.title, size, look::titleFont(), kPictureWidth - 56, 3);
    for (size_t i = 0; i < lines.size(); i++)
        look::text(vg, lines[i], x + 28, y + kPictureHeight - 28 - (lines.size() - 1 - i) * size, size,
                   look::titleFont(), a(own.ink));
}

void FavoritesWall::drawTile(NVGcontext* vg, Tile& tile, bool on) {
    const look::Colors c = look::colorsOf(look::current());
    const Rect p = placeOf(tile);
    const float x = p.getMinX(), y = p.getMinY(), w = p.getWidth(), h = p.getHeight();
    if (x > getX() + look::kWidth || x + w < getX())
        return;
    if (on)
        look::rect(vg, x - kOutline, y - kOutline, w + 2 * kOutline, h + 2 * kOutline, a(c.ink));
    const bool card = tile.texture <= 0 && tile.cover == Tile::Cover::None;
    if (tile.texture > 0)
        look::picture(vg, tile.texture, tile.width, tile.height, x, y, w, h, getAlpha());
    else
        look::rect(vg, x, y, w, h, a(card ? c.ink : c.floor));
    if (card) {
        const float size = 20 * w / kCardWidth;
        const std::vector<std::string> lines = look::wrapped(vg, tile.title, size, look::titleFont(), w - 18, 5);
        for (size_t i = 0; i < lines.size(); i++)
            look::text(vg, lines[i], x + 9, y + 26 + i * size * 1.1f, size, look::titleFont(), a(c.wall));
    }
    const bool pc = tile.from == From::Pc, installed = tile.from == From::Switch;
    const look::Colors badge = look::colorsOf(pc ? "pc" : installed ? "switch" : "emulators");
    const std::string from = pc ? "PC" : installed ? "Switch" : "home/emulator"_i18n;
    const float width = look::measure(vg, from, kBadgeText, look::boldFont()) + 16;
    look::rect(vg, x, y + h - kBadge, width, kBadge, a(badge.wall));
    look::text(vg, from, x + 8, y + h - kBadge / 2 + kBadgeText * 0.35f, kBadgeText, look::boldFont(), a(badge.ink));
}

void FavoritesWall::draw(NVGcontext* vg, float x, float y, float, float, Style, FrameContext*) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    layout();
    if (!dragging)
        look::spring(scroll, speed, goal, 130, dt);
    // A stream that just ended is still being torn down: decoding covers
    // meanwhile has crashed and frozen the console.
    if (!MoonlightSession::activeSession()) {
        loadCovers();
        loadPicture();
    }
    if (!settled) {
        showSelected();
        scroll = goal;
        settled = std::none_of(tiles.begin(), tiles.end(),
                               [](const auto& tile) { return tile->cover == Tile::Cover::Reading; });
    }

    const look::Colors c = look::colorsOf(look::current());
    if (tiles.empty()) {
        if (searching)
            return;
        look::text(vg, "home/fav_empty"_i18n, x + kLeft, y + 372, 74, look::titleFont(), a(c.ink));
        look::text(vg, "home/fav_empty_detail"_i18n, x + kLeft + 2, y + 410, 26, look::textFont(), a(c.ink));
        return;
    }
    drawName(vg, *selected(), x, y);
    drawPicture(vg);
    if (recent)
        look::text(vg, "home/recent"_i18n, x + kLeft + 2, y + 378, 20, look::textFont(), a(c.ink));
    float pushed = 0;
    for (size_t i = 0; i < tiles.size(); i++) {
        Tile& tile = *tiles[i];
        tile.big += ((i == at ? 1 : 0) - tile.big) * (1 - std::exp(-dt * 16));
        tile.pushed = pushed + tile.big * kOutline;
        pushed += tile.big * extraOf(tile.w);
    }
    for (size_t i = 0; i < tiles.size(); i++)
        if (i != at)
            drawTile(vg, *tiles[i], false);
    drawTile(vg, *selected(), true);
}
