//
//  favorites_wall.cpp
//  Equinox
//

#include "MoonlightSession.hpp"
#include "favorites_wall.hpp"

#include "BoxArtManager.hpp"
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
#include "switch_view.hpp"

#include <filesystem>
#include <system_error>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace brls;
using namespace brls::literals;

namespace {

// Places in the room, in its 1280x720 space.
constexpr float kLeft = 64, kRight = 1216;
constexpr float kNameBase = 150, kNameSize = 58, kNameMin = 40, kSourceSize = 24;
constexpr float kColumn = (kRight - kLeft) / 6, kRow = 192;
constexpr float kTop = 176; // of the first row, when its game is selected
constexpr float kCoverWidth = 168, kCoverHeight = 138, kGrow = 0.17f;
constexpr float kCardWidth = 104; // of a game with no cover
constexpr float kBadge = 25, kBadgeText = 19; // under the cover

std::string pcKey(const Host& host, const App& app) {
    return "pc|" + host.mac + "|" + host.hostname + "|" + std::to_string(app.app_id);
}

std::string switchKey(uint64_t id) { return "switch|" + std::to_string(id); }

std::string consoleKey(const std::string& console, const std::string& romFile) {
    return "rom|" + console + "|" + romFile;
}

} // namespace

FavoritesWall::FavoritesWall(PcShelf& pcs) : pcs(pcs) {
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    const auto move = [this](ControllerButton button, int right, int down) {
        registerAction("", button, [this, right, down](View*) { return step(right, down); }, true, true,
                       SOUND_FOCUS_CHANGE);
    };
    move(BUTTON_NAV_LEFT, -1, 0);
    move(BUTTON_NAV_RIGHT, 1, 0);
    move(BUTTON_NAV_UP, 0, -1);
    move(BUTTON_NAV_DOWN, 0, 1);
    registerClickAction([this](View*) {
        pick();
        return true;
    });
    registerAction("app_list/unstar"_i18n, BUTTON_Y, [this](View*) {
        unstar();
        return true;
    });
#if defined(PLATFORM_SWITCH)
    registerAction("forwarder/make"_i18n, BUTTON_X, [this](View*) {
        makeShortcut();
        return true;
    });
#endif

    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            tap(status.position.x, status.position.y);
    }));
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            dragging = status.state == GestureState::START || status.state == GestureState::STAY;
            if (status.state == GestureState::UNSURE)
                return;
            if (dragging) {
                scroll = std::clamp(scroll + status.delta.y / kRow, 0.0f, (float)lastTop());
                speed = 0;
            }
            top = (int)std::lround(scroll);
            // The selected game stays on the screen.
            const int row = (int)at / columns(), seen = std::clamp(row, top, top + 1);
            if (!dragging && seen != row)
                moveTo(std::min(at + (seen - row) * columns(), tiles.size() - 1));
        },
        PanAxis::VERTICAL));

#if defined(EQX_EMU_UI)
    downloads = DownloadService::instance().subscribe([this](const DlEvent& event) {
        if (event.state == emu::DlState::Done && event.result == emu::DlResult::Done)
            for (const auto& tile : tiles)
                if (tile->console && emu::coverId(tile->console->slug, tile->rom.title) == event.id)
                    tile->cover = Tile::Cover::Unread;
    });
#endif
    fill();
}

FavoritesWall::~FavoritesWall() {
    *alive = false;
#if defined(EQX_EMU_UI)
    DownloadService::instance().unsubscribe(downloads);
#endif
}

// MARK: - The games

void FavoritesWall::fill() {
    const std::string was = selected() ? selected()->key : "";
    const int columnsWere = columns();
    std::vector<std::unique_ptr<Tile>> old = std::move(tiles);
    tiles.clear();
    const auto add = [&](const std::string& key) -> Tile& {
        const auto found = std::find_if(old.begin(), old.end(), [&](const auto& t) { return t && t->key == key; });
        tiles.push_back(found == old.end() ? std::make_unique<Tile>() : std::move(*found));
        tiles.back()->key = key;
        return *tiles.back();
    };
    for (const Host& host : Settings::instance().hosts())
        for (const App& app : host.favorites) {
            if (isHiddenApp(app.name))
                continue;
            Tile& tile = add(pcKey(host, app));
            tile.title = app.name;
            tile.host = host;
            tile.app = AppInfo{app.name, app.app_id};
        }
#if defined(EQX_EMU_UI)
    for (const SwitchFavorite& favorite : Settings::instance().switch_favorites()) {
        Tile& tile = add(switchKey(favorite.id));
        tile.from = Tile::From::Switch;
        tile.title = favorite.title;
        tile.game = favorite.id;
    }
    for (const emu::Console& console : emu::consoles())
        for (const LocalFavorite& favorite : Settings::instance().local_favorites()) {
            if (favorite.console != console.slug)
                continue;
            Tile& tile = add(consoleKey(console.slug, favorite.romFile));
            tile.title = emu::displayName(favorite.title);
            tile.from = Tile::From::Emulator;
            tile.console = &console;
            tile.rom.path = emu::pathsFor(console).roms + "/" + favorite.romFile;
            tile.rom.fileName = favorite.romFile;
            tile.rom.title = favorite.title;
        }
#endif
    // The covers were read for the other size.
    if (columns() != columnsWere)
        for (const auto& tile : tiles)
            tile->cover = Tile::Cover::Unread;
    size_t next = tiles.empty() ? 0 : std::min(at, tiles.size() - 1);
    for (size_t i = 0; i < tiles.size(); i++)
        if (tiles[i]->key == was)
            next = i;
    moveTo(next);
}

void FavoritesWall::lookAgain() {
    dive.back();
    fill();
    for (const auto& tile : tiles)
        tile->cover = Tile::Cover::Unread;
}

void FavoritesWall::select(const std::string& console, const std::string& romFile) {
    for (size_t i = 0; i < tiles.size(); i++)
        if (tiles[i]->key == consoleKey(console, romFile))
            moveTo(i);
    scroll = (float)top;
}

HostLink* FavoritesWall::linkOf(const Tile& tile) const {
    for (const auto& link : pcs.all())
        if (link->getHost().mac == tile.host.mac && link->getHost().hostname == tile.host.hostname)
            return link.get();
    return nullptr;
}

std::string FavoritesWall::sourceOf(const Tile& tile) const {
    if (tile.from == Tile::From::Switch)
        return std::string("Switch") + (tile.gone ? "  ·  " + "switch/missing"_i18n : "");
    if (tile.from == Tile::From::Emulator)
        return tile.console->name + (tile.gone ? "  ·  " + "favorites/rom_gone"_i18n : "");
    const HostLink* link = linkOf(tile);
    const bool away = link && (link->getState() == HostState::ASLEEP || link->getState() == HostState::UNREACHABLE);
    return tile.host.hostname + (away ? "  ·  " + link->statusText() : "");
}

void FavoritesWall::pick() {
    if (!selected())
        onEmpty();
    else if (!selected()->gone || selected()->from == Tile::From::Switch)
        play(*selected());
}

void FavoritesWall::play(Tile& tile) {
    const auto picture = [this] {
        const Tile* t = selected();
        if (!t)
            return Dive::Picture{};
        const Rect place = placeOf(*t, at);
        return Dive::Picture{t->texture,   t->width,     t->height,         place.getMinX(),
                             place.getMinY(), place.getWidth(), place.getHeight()};
    };
    if (tile.from == Tile::From::Pc) {
        dive.start(picture, [host = tile.host, game = tile.app] { HostLink::play(host, game); });
        return;
    }
#if defined(EQX_EMU_UI)
    if (tile.from == Tile::From::Switch) {
        openSwitchGame(tile.game, tile.title, alive, [this, key = tile.key](bool here) {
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
    brls::sync([this, token, picture, console = tile.console, rom = tile.rom] {
        if (!*token)
            return;
        dive.start(picture, [this, token, console, rom] {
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

void FavoritesWall::unstar() {
    const Tile* tile = selected();
    if (!tile)
        return;
    if (tile->from == Tile::From::Switch)
        Settings::instance().toggle_switch_favorite({tile->game, tile->title});
    else if (tile->from == Tile::From::Emulator)
        Settings::instance().toggle_local_favorite({tile->console->slug, tile->rom.fileName, tile->rom.title});
    else
        Settings::instance().remove_favorite(tile->host, tile->app.app_id);
    fill();
}

void FavoritesWall::makeShortcut() {
#if defined(PLATFORM_SWITCH)
    if (!selected() || selected()->from != Tile::From::Pc)
        return;
    const Host host = selected()->host;
    const App app{selected()->app.name, selected()->app.app_id};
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

// MARK: - Walking

int FavoritesWall::rows() const { return ((int)tiles.size() + columns() - 1) / columns(); }

void FavoritesWall::moveTo(size_t index) {
    at = index;
    dragging = false;
    const int row = (int)at / columns();
    top = std::clamp(std::clamp(top, row - 1, row), 0, lastTop());
    applyActions();
}

void FavoritesWall::applyActions() {
    updateActionHint(BUTTON_A, !selected()                                ? "PC"
                               : selected()->from == Tile::From::Switch ? "home/open"_i18n
                                                                        : "emu/play"_i18n);
    setActionAvailable(BUTTON_A, !selected() || !selected()->gone || selected()->from == Tile::From::Switch);
    setActionAvailable(BUTTON_Y, selected());
    setActionAvailable(BUTTON_X, selected() && selected()->from == Tile::From::Pc);
    Application::getGlobalHintsUpdateEvent()->fire();
}

bool FavoritesWall::step(int right, int down) {
    const int column = (int)at % columns() + right, row = (int)at / columns() + down;
    if (column < 0 || column >= columns() || row < 0 || row >= rows())
        return false;
    // The last row may be short.
    const size_t next = std::min((size_t)(row * columns() + column), tiles.size() - 1);
    if (next == at)
        return false;
    moveTo(next);
    return true;
}

void FavoritesWall::tap(float x, float y) {
    Application::giveFocus(this);
    if (tiles.empty()) {
        pick();
        return;
    }
    const auto hit = [&](size_t i) {
        const Rect place = placeOf(*tiles[i], i);
        return (int)i / columns() >= top && x >= place.getMinX() && x < place.getMaxX() && y >= place.getMinY() &&
               y < place.getMaxY() + kBadge;
    };
    // The selected one is over the others.
    if (hit(at)) {
        pick();
        return;
    }
    for (size_t i = 0; i < tiles.size(); i++)
        if (hit(i)) {
            moveTo(i);
            return;
        }
}

// MARK: - Covers

void FavoritesWall::Tile::drop() {
    ticket->fetch_add(1);
    if (texture > 0)
        nvgDeleteImage(Application::getNVGContext(), texture);
    texture = 0;
    cover = Cover::Unread;
}

// Only the rows on the screen and the ones next to them keep theirs.
void FavoritesWall::loadCovers() {
    for (size_t i = 0; i < tiles.size(); i++) {
        Tile& tile = *tiles[i];
        const int row = (int)i / columns();
        if (row < top - 1 || row > top + 2) {
            if (tile.cover != Tile::Cover::Unread || tile.texture > 0)
                tile.drop();
        } else if (tile.cover == Tile::Cover::Unread) {
            read(tile);
        } else if (tile.cover == Tile::Cover::None && !tile.asked) {
            ask(tile);
        }
    }
}

void FavoritesWall::read(Tile& tile) {
    tile.cover = Tile::Cover::Reading;
    const unsigned wanted = tile.ticket->fetch_add(1) + 1;
    const int height = (int)(kCoverHeight * scale() * (1 + kGrow) * Application::windowScale);
    std::string path;
    const emu::Console* console = tile.console;
    const bool installed = tile.from == Tile::From::Switch;
    if (tile.from == Tile::From::Pc)
        path = BoxArtManager::get_texture_path(tile.host, tile.app.app_id);
#if defined(EQX_EMU_UI)
    else if (console)
        path = emu::coverPath(emu::pathsFor(*console), tile.rom.title);
#endif
    reader.async([this, target = &tile, ticket = tile.ticket, wanted, height, path, installed, game = tile.game, console,
                  rom = tile.rom] {
        if (ticket->load() != wanted)
            return;
        DecodedImage image;
        bool gone = false, missed = false;
        if (!installed)
            image = decodeImageFile(path, 1, height);
#if defined(EQX_EMU_UI)
        if (installed) {
            image = decodeImageData(switchgames::icon(game), 1, height);
            gone = !switchgames::isPlayable(game);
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
            target->width = image.width;
            target->height = image.height;
            target->gone = gone;
            target->asked = target->asked || missed;
            target->cover = target->texture > 0 ? Tile::Cover::Shown : Tile::Cover::None;
            if (target == selected())
                applyActions();
        });
    });
}

void FavoritesWall::ask(Tile& tile) {
    if (tile.from == Tile::From::Switch)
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

// MARK: - Drawing

Rect FavoritesWall::placeOf(const Tile& tile, size_t index) {
    const float s = scale();
    float w = kCardWidth * s, h = kCoverHeight * s;
    if (tile.texture > 0) {
        const float k = s * std::min(kCoverWidth / tile.width, kCoverHeight / tile.height);
        w = tile.width * k;
        h = tile.height * k;
    }
    const float grown = 1 + kGrow * tile.big;
    const float middle = kLeft + (index % columns() + 0.5f) * kColumn * s;
    const float base = kTop + kCoverHeight * s * (1 + kGrow) + ((int)index / columns() - scroll) * kRow;
    return Rect(getX() + middle - w * grown / 2, getY() + base - h * grown, w * grown, h * grown);
}

void FavoritesWall::draw(NVGcontext* vg, float x, float y, float, float, Style, FrameContext*) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    if (!dragging)
        look::spring(scroll, speed, (float)top, 130, dt);
    // A stream that just ended is still being torn down: decoding covers
    // meanwhile has crashed and frozen the console.
    if (!MoonlightSession::activeSession())
        loadCovers();

    const look::Colors c = look::colorsOf(look::current());
    const Tile* current = selected();
    if (!current) {
        look::text(vg, "home/fav_empty"_i18n, x + kLeft, y + 372, 74, look::titleFont(), a(c.ink));
        look::text(vg, "home/fav_empty_detail"_i18n, x + kLeft + 2, y + 410, 26, look::textFont(), a(c.ink));
        return;
    }

    const std::string source = sourceOf(*current);
    const float sourceWidth = look::measure(vg, source, kSourceSize, look::textFont());
    const float space = kRight - kLeft - sourceWidth - 20;
    const float full = look::measure(vg, current->title, kNameSize, look::titleFont());
    const float size = full > space ? std::max(kNameMin, std::floor(kNameSize * space / full)) : kNameSize;
    const float nameWidth = look::text(vg, look::elided(vg, current->title, size, look::titleFont(), space), x + kLeft,
                                       y + kNameBase, size, look::titleFont(), a(c.ink));
    look::text(vg, source, x + kLeft + nameWidth + 20, y + kNameBase, kSourceSize, look::textFont(), a(c.ink));

    nvgSave(vg);
    nvgIntersectScissor(vg, x, y + kTop - 10, look::kWidth, look::kFloor - kTop + 10);
    const auto drawTile = [&](size_t i) {
        Tile& tile = *tiles[i];
        // The rows above go out before they reach the name.
        const float seen = std::clamp(1 + ((int)i / columns() - scroll) * 2, 0.0f, 1.0f);
        if (seen <= 0)
            return;
        const Rect place = placeOf(tile, i);
        const float px = place.getMinX(), py = place.getMinY(), w = place.getWidth(), h = place.getHeight();
        look::rect(vg, px + 8, py + 8, w, h + kBadge, a(look::fade(c.floor, seen)));
        const bool pc = tile.from == Tile::From::Pc, installed = tile.from == Tile::From::Switch;
        const look::Colors badge = look::colorsOf(pc ? "pc" : installed ? "switch" : "emulators");
        const std::string from = pc ? "PC" : installed ? "Switch" : "home/emulator"_i18n;
        const float letters =
            std::min(kBadgeText, kBadgeText * (w - 8) / look::measure(vg, from, kBadgeText, look::boldFont()));
        look::rect(vg, px, py + h, w, kBadge, a(look::fade(badge.wall, seen)));
        look::text(vg, from, px + w / 2, py + h + kBadge / 2 + letters * 0.35f, letters, look::boldFont(),
                   a(look::fade(badge.ink, seen)), NVG_ALIGN_CENTER);
        if (tile.texture > 0) {
            look::picture(vg, tile.texture, tile.width, tile.height, px, py, w, h, getAlpha() * seen);
            return;
        }
        look::rect(vg, px, py, w, h, a(look::fade(c.ink, tile.cover == Tile::Cover::None ? seen : seen * 0.15f)));
        if (tile.cover != Tile::Cover::None)
            return;
        const float line = 21 * w / kCardWidth;
        const std::vector<std::string> lines =
            look::wrapped(vg, tile.title, line, look::titleFont(), w - 20, 5);
        for (size_t l = 0; l < lines.size(); l++)
            look::text(vg, lines[l], px + 10, py + h - 12 - (lines.size() - 1 - l) * line * 1.1f, line,
                       look::titleFont(), a(look::fade(c.wall, seen)));
    };
    const size_t first = (size_t)std::max(0, (int)scroll - 1) * columns();
    const size_t end = std::min(tiles.size(), first + 5 * columns());
    for (size_t i = 0; i < tiles.size(); i++)
        tiles[i]->big += ((i == at ? 1 : 0) - tiles[i]->big) * (1 - std::exp(-dt * 16));
    for (size_t i = first; i < end; i++)
        if (i != at)
            drawTile(i);
    if (at >= first && at < end)
        drawTile(at);
    nvgRestore(vg);
}
