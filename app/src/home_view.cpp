//
//  home_view.cpp
//  Equinox
//

#include "home_view.hpp"

#include "about_tab.hpp"
#include "favorites_wall.hpp"
#include "look.hpp"
#include "room_frame.hpp"
#include "pc_saves_service.hpp"
#include "settings_view.hpp"

#if defined(EQX_EMU_UI)
#include "console_shelf_view.hpp"
#include "download_service.hpp"
#include "downloads_view.hpp"
#include "torrent_rows.hpp"
#include "emu/EmuLauncher.hpp"
#include "emu/RomScan.hpp"
#include "emu_video_view.hpp"
#include "emulators.hpp"
#include "library_view.hpp"
#include "ports_view.hpp"
#include "switch_view.hpp"
#else
class DownloadsRefresh {};
#endif

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kSide = 64, kTabBase = 66, kTabSize = 36, kTabGap = 30, kTopHeight = 92;
constexpr float kTabButton = kHintSquare + kTabGap; // L and R, around the tabs
constexpr float kSwipe = 90;
constexpr float kEmulatorsUp = 56; // the last row shows too

bool isInside(View* view, View* ancestor) {
    for (View* v = view; v; v = v->hasParent() ? v->getParent() : nullptr)
        if (v == ancestor)
            return true;
    return false;
}

std::string clockText() {
    const std::time_t now = std::time(nullptr);
    char text[8] = "";
    if (const std::tm* local = std::localtime(&now))
        std::strftime(text, sizeof text, "%H:%M", local);
    return text;
}
} // namespace

// The games of the console are played from the library, which marks the ones
// that are installed. The room of the Switch stays in the code, out of the menu.
constexpr bool kSwitchRoom = false;

HomeView::HomeView() {
    instance = this;
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    main.rooms.push_back({"home", [this] { return makeFavorites(); }, [this] { favorites->lookAgain(); }});
#if defined(EQX_EMU_UI)
    // The library comes first on the right of Home.
    if (kSwitchRoom)
        main.rooms.push_back(
            {"switch", [this] { return installed = new SwitchView(); }, [this] { installed->load(); }});
    main.rooms.push_back({"library", [this] { return library = new LibraryView(); }, [this] { library->lookAgain(); }});
#endif
    main.rooms.push_back({"pc", [this] { return new PcGamesView(pcs); }, nullptr});
    hosts.rooms.push_back({"hosts", [this] { return new HostsView(pcs); }, nullptr});
#if defined(EQX_EMU_UI)
    main.rooms.push_back({"emulators", [this] { return makeEmulators(); }, [this] { fillEmulators(); }});
    for (const emu::Console& console : emu::consoles()) {
        const emu::Console* target = &console;
        consoles.rooms.push_back({console.slug, [this, target] { return makeConsole(*target); }, nullptr});
    }
#endif
#if defined(EQX_EMU_UI)
    main.rooms.push_back({"ports", [] { return new PortsView(); }, nullptr});
#endif
#if defined(EQX_EMU_UI)
    main.rooms.push_back({"downloads", [] { return new DownloadsView(); }, nullptr});
    downloads = std::make_unique<DownloadsRefresh>([this] {
        const emu::DlOverview overview = DownloadService::instance().overview();
        float running = 0;
        for (const emu::DlGroup& group : overview.groups)
            if (group.running > 0)
                running = downloads->progressOf(group);
        downloadsProgress = overview.active() > 0 ? overview.progress(running) : -1;
    });
#endif
    main.rooms.push_back({"settings", [this] { return makeSettings(); }, nullptr});

    pcs.onChanged = [this] {
        if (auto* page = dynamic_cast<PcGamesView*>(main.rooms[main.find("pc")].page))
            page->fill();
        if (auto* page = dynamic_cast<HostsView*>(hosts.rooms[0].page))
            page->fill();
        if (favorites)
            favorites->pcsChanged();
        // The PC outbox asks only the PCs that are on.
        std::vector<Host> online;
        for (const auto& link : pcs.all())
            if (link->online())
                online.push_back(link->getHost());
        PcSavesService::instance().setOnlineHosts(std::move(online));
    };
    PcSavesService::instance().setHomeShown([] { return HomeView::onTop(); });
    pcs.rebuild();

    const auto side = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) {
            return move(direction);
        }, true, true, SOUND_FOCUS_CHANGE);
    };
    side(BUTTON_LB, -1);
    side(BUTTON_RB, 1);
    // Or the focus would go to the room next to this one.
    for (ControllerButton button : {BUTTON_NAV_LEFT, BUTTON_NAV_RIGHT})
        registerAction("", button, [](View*) { return true; }, true, true);
    registerAction("home/exit"_i18n, BUTTON_B, [this](View*) {
        if (below)
            goUp();
        else
            confirmExit();
        return true;
    }, false, false, SOUND_BACK);
    addGestureRecognizer(new PanGestureRecognizer(
        [this](PanGestureStatus status, Sound*) {
            const float moved = status.position.x - status.startPosition.x;
            if (status.state == GestureState::END && std::fabs(moved) > kSwipe)
                move(moved > 0 ? -1 : 1);
        },
        PanAxis::HORIZONTAL));

    auto* top = new Box();
    top->setPositionType(PositionType::ABSOLUTE);
    top->setPositionTop(0);
    top->setPositionLeft(0);
    top->setWidth(look::kWidth);
    top->setHeight(kTopHeight);
    top->addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        Floor& floor = level();
        const auto tabs = floor.tabs;
        if (status.state != GestureState::END || tabs.empty())
            return;
        for (size_t i = 0; i < tabs.size(); i++)
            if (status.position.x >= tabs[i].first && status.position.x < tabs[i].second)
                go(floor, i, true);
        if (status.position.x < tabs.front().first)
            move(-1);
        else if (status.position.x >= tabs.back().second && status.position.x < tabs.back().second + kTabButton)
            move(1);
    }));
    addView(top);

#if defined(EQX_EMU_UI)
    Emulators::listen([](const emu::Console& console, Emulators::Event event) {
        const emu::Console* target = &console;
        brls::sync([target, event] {
            if (instance)
                instance->emulatorChanged(*target, event == Emulators::Event::Opened);
        });
    });
#endif
    look::enter(here().id);
}

HomeView::~HomeView() {
    if (instance == this) {
        instance = nullptr;
        PcSavesService::instance().setHomeShown(nullptr);
        PcSavesService::instance().setOnlineHosts({});
    }
}

bool HomeView::onTop() {
    if (!instance)
        return false;
    const std::vector<Activity*>& stack = Application::getActivitiesStack();
    return !stack.empty() && stack.back() == instance->getParentActivity();
}

View* HomeView::create() { return new HomeView(); }

// MARK: - Walking

size_t HomeView::Floor::wrap(int place) const {
    const int count = (int)rooms.size();
    return (size_t)((place % count + count) % count);
}

size_t HomeView::Floor::nearest() const { return wrap((int)std::lround(cam)); }

float HomeView::Floor::offset(size_t room) const {
    const float count = (float)rooms.size();
    float away = std::fmod((float)room - cam, count);
    if (away > count / 2)
        away -= count;
    if (away < -count / 2)
        away += count;
    return away;
}

void HomeView::Floor::turnTo(size_t room) {
    const int count = (int)rooms.size();
    int step = (int)room - (int)at();
    if (step > count / 2)
        step -= count;
    if (step < -count / 2)
        step += count;
    goal += step;
}

size_t HomeView::Floor::find(const std::string& id) const {
    for (size_t i = 0; i < rooms.size(); i++)
        if (rooms[i].id == id)
            return i;
    return 0;
}

bool HomeView::move(int direction) {
    if (level().rooms.size() < 2)
        return false;
    leave();
    level().goal += direction;
    look::enter(here().id);
    return true;
}

void HomeView::go(Floor& floor, size_t room, bool animate) {
    const bool sameFloor = &floor == &level();
    if (sameFloor && room == floor.at())
        return;
    leave();
    floor.turnTo(room);
    below = &floor != &main;
    if (below && under != &floor) {
        under = &floor;
        depth = 0;
    }
    if (below && !sameFloor)
        floor.cam = (float)floor.goal;
    if (!animate) {
        main.cam = (float)main.goal;
        depth = below ? 1 : 0;
    }
    look::enter(here().id);
    updateActionHint(BUTTON_B, below ? "home/back"_i18n : "home/exit"_i18n);
}

void HomeView::goUp() {
    if (under == &consoles && emulators)
        emulators->select(here().id);
    go(main, main.at(), true);
}

// Until the camera gets there, nothing else takes the buttons.
void HomeView::leave() {
    arrived = false;
    Application::giveFocus(this);
}

void HomeView::arrive() {
    arriving = false;
    Room& room = here();
    const bool known = room.page != nullptr;
    showPage(room);
    arrived = true;
    if (known && room.again)
        room.again();
    if (Application::getCurrentFocus() == this)
        Application::giveFocus(room.page);
#if defined(EQX_EMU_UI)
    if (room.id == "emulators" || emu::findConsole(room.id))
        Emulators::checkUpdates();
#endif
}

void HomeView::showPage(Room& room) {
    if (!room.page) {
        room.page = room.make();
        room.page->setPositionType(PositionType::ABSOLUTE);
        room.page->setPositionTop(0);
        room.page->setPositionLeft(0);
        room.page->setWidth(look::kWidth);
        room.page->setHeight(look::kHeight);
        addView(room.page, 0);
    }
    if (room.page->getVisibility() != Visibility::VISIBLE)
        room.page->setVisibility(Visibility::VISIBLE);
}

void HomeView::removePage(Room& room) {
    if (!room.page)
        return;
    View* page = room.page;
    room.page = nullptr;
    if (isInside(Application::getCurrentFocus(), page))
        leave();
    removeView(page);
}

void HomeView::placePage(Room& room, float offsetX, float offsetY, float alpha) {
    if (!room.page || room.page->getVisibility() != Visibility::VISIBLE)
        return;
    if (alpha <= 0 && &room != &here()) {
        room.page->setVisibility(Visibility::INVISIBLE);
        return;
    }
    room.page->setAlpha(std::clamp(alpha, 0.0f, 1.0f));
    room.page->setTranslationX(offsetX);
    room.page->setTranslationY(offsetY);
}

void HomeView::draw(NVGcontext* vg, float x, float y, float width, float height, Style style, FrameContext* ctx) {
    const Time now = getCPUTimeUsec();
    const float dt = lastFrame ? std::min(0.05f, (now - lastFrame) / 1e6f) : 0;
    lastFrame = now;
    float left = 0;
    for (Floor* floor : {&main, &hosts, &consoles}) {
        look::spring(floor->cam, floor->speed, (float)floor->goal, 70, dt);
        left += std::fabs(floor->cam - floor->goal);
    }
    look::spring(depth, depthSpeed, below ? 1.0f : 0.0f, 60, dt);
    left += std::fabs(depth - (below ? 1 : 0));
    if (left < 0.0015f) {
        for (Floor* floor : {&main, &hosts, &consoles})
            floor->cam = (float)floor->goal;
        depth = below ? 1 : 0;
    }

    // At rest the frame's own room is enough.
    const auto drawFloor = [&](const Floor& floor, float up) {
        for (size_t i = 0; i < floor.rooms.size(); i++) {
            const float away = floor.offset(i) * look::kWidth;
            if (std::fabs(away) < look::kWidth)
                look::drawRoom(vg, floor.rooms[i].id, x + away, y + up, -away * 0.35f);
        }
    };
    if (left >= 0.0015f) {
        if (depth < 1)
            drawFloor(main, -depth * look::kHeight);
        if (depth > 0)
            drawFloor(*under, (1 - depth) * look::kHeight);
    }
    const auto placeFloor = [this](Floor& floor, float down) {
        for (size_t i = 0; i < floor.rooms.size(); i++) {
            const float away = floor.offset(i);
            placePage(floor.rooms[i], away * look::kWidth, down * look::kHeight,
                      1 - (std::fabs(away) + std::fabs(down)) * 9);
        }
    };
    placeFloor(main, -depth);
    for (Floor* floor : {&hosts, &consoles})
        placeFloor(*floor, floor == under ? 1 - depth : 1);

    if (!arrived && !arriving && left < 0.1f) {
        arriving = true;
        brls::sync([] {
            if (instance && instance->arriving)
                instance->arrive();
        });
    }

    drawTop(vg, x, y);
    Box::draw(vg, x, y, width, height, style, ctx);
}

void HomeView::drawTop(NVGcontext* vg, float x, float y) {
#if defined(EQX_EMU_UI)
    downloads->tick();
#endif
    const Floor& shown = depth > 0.5f ? *under : main;
    const std::string clock = clockText();
    const float clockWidth =
        look::text(vg, clock, x + look::kWidth - kSide, y + kTabBase, 26, look::boldFont(),
                   a(look::colorsOf(shown.rooms[shown.nearest()].id).ink), NVG_ALIGN_RIGHT);
    const float right = look::kWidth - kSide - clockWidth - 20;
    drawTabs(vg, main, x, y + kTabBase - depth * look::kHeight, right);
    if (depth <= 0)
        return;
    const float base = y + kTabBase + (1 - depth) * look::kHeight;
    if (under == &hosts)
        look::text(vg, "hosts/title"_i18n, x + kSide, base, kTabSize, look::titleFont(),
                   a(look::colorsOf("hosts").ink));
    else
        drawTabs(vg, *under, x, base, right);
}

void HomeView::drawTabs(NVGcontext* vg, Floor& floor, float x, float base, float right) {
    const look::Colors colors = look::colorsOf(floor.rooms[floor.nearest()].id);
    const NVGcolor ink = colors.ink;
    std::vector<std::string> names;
    float total = 0;
    for (const Room& room : floor.rooms) {
        names.push_back(look::wallName(room.id));
        total += look::measure(vg, names.back(), kTabSize, look::titleFont()) + kTabGap;
    }
    const float scale = std::min(1.0f, (right - kSide - 2 * kTabButton) / total);
    float tx = x + kSide;
    drawButton(vg, buttonName(BUTTON_LB), tx, base - 30, kHintSquare, a(ink), a(colors.floor));
    tx += kTabButton;
    floor.tabs.clear();
    for (size_t i = 0; i < floor.rooms.size(); i++) {
        const bool on = i == floor.at();
        const float w = look::text(vg, names[i], tx, base, kTabSize * scale, look::titleFont(),
                                   a(look::fade(ink, on ? 1 : colors.inactive)));
        if (on)
            look::rect(vg, tx, base + 9, w, 5, a(ink));
        if (floor.rooms[i].id == "downloads" && downloadsProgress >= 0) {
            look::rect(vg, tx, base + 18, w, 4, a(look::fade(ink, 0.3f)));
            look::rect(vg, tx, base + 18, w * downloadsProgress, 4, a(ink));
        }
        floor.tabs.emplace_back(tx - kTabGap * scale / 2, tx + w + kTabGap * scale / 2);
        tx += w + kTabGap * scale;
    }
    drawButton(vg, buttonName(BUTTON_RB), tx, base - 30, kHintSquare, a(ink), a(colors.floor));
}

View* HomeView::getDefaultFocus() {
    if (arrived && here().page)
        if (View* focus = here().page->getDefaultFocus())
            return focus;
    return this;
}

// MARK: - Rooms

View* HomeView::makeFavorites() {
    favorites = new FavoritesWall(pcs);
    favorites->onEmpty = [this] { go(main, main.find("pc"), true); };
    return favorites;
}

View* HomeView::makeEmulators() {
    emulators = new RoomMenu();
    emulators->raise(kEmulatorsUp);
    fillEmulators();
    emulators->select(consoles.rooms[consoles.at()].id);
    return emulators;
}

void HomeView::fillEmulators() {
#if defined(EQX_EMU_UI)
    if (!emulators)
        return;
    // Only the latest read fills the room, in any HomeView.
    static uint64_t emulatorsRead = 0;
    const uint64_t read = ++emulatorsRead;
    brls::async([read] {
        std::vector<Emulators::Disk> disks;
        for (const emu::Console& console : emu::consoles())
            disks.push_back(Emulators::readDisk(console));
        brls::sync([read, disks] {
            if (instance && emulatorsRead == read)
                instance->fillEmulators(disks);
        });
    });
#endif
}

void HomeView::fillEmulators(const std::vector<Emulators::Disk>& disks) {
#if defined(EQX_EMU_UI)
    if (!emulators)
        return;
    std::vector<RoomItem> rows;
    const auto& all = emu::consoles();
    for (size_t i = 0; i < all.size() && i < disks.size(); i++) {
        const emu::Console& console = all[i];
        const Emulators::Disk& disk = disks[i];
        const emu::Console* target = &console;
        const emu::ConsolePaths paths = emu::pathsFor(console);
        const bool installed = Emulators::installed(console, disk);
        const int count = installed ? disk.roms : -1;
        const std::string notice = Emulators::notice(console, disk);
        const std::string line = emuRunnerLine(console, disk.record);
        const std::string state = !installed        ? "emu/not_installed"_i18n
                                  : !notice.empty() ? notice
                                  : count < 0       ? line
                                  : count == 1      ? "hosts/games_one"_i18n
                                                    : brls::getStr("hosts/games_count", count);
        rows.push_back({console.slug, {console.name, "", state, false, true}, "home/open"_i18n,
                        [this, target] { openConsole(*target, true); }, nullptr, [target, paths, installed, count, line] {
                            RoomInfo info;
                            const std::string photo = BRLS_RESOURCES + ("img/consoles/" + target->slug) + ".png";
                            info.cutOut = std::ifstream(photo).good();
                            if (info.cutOut)
                                info.cover = photo;
                            else if (count >= 0)
                                info.big = std::to_string(count);
                            else
                                info.placeholder = target->name;
                            info.facts = installed ? line : "emu/not_installed"_i18n;
                            info.text = brls::getStr("emu/roms_folder", paths.roms);
                            return info;
                        }});
    }
    bool any = false;
    for (size_t i = 0; i < all.size() && i < disks.size(); i++)
        any = any || Emulators::installed(all[i], disks[i]);
    if (any) {
        RoomItem item;
        item.key = "update";
        item.row = {"emu/update_all"_i18n, "", Emulators::updateAllState(disks), false, true};
        item.pick = [] { Emulators::updateAll(); };
        item.info = [disks] {
            RoomInfo info;
            const auto& all = emu::consoles();
            for (size_t i = 0; i < all.size() && i < disks.size(); i++) {
                if (!Emulators::installed(all[i], disks[i]))
                    continue;
                const std::string notice = Emulators::notice(all[i], disks[i]);
                info.text += emuRunnerLine(all[i], disks[i].record) + (notice.empty() ? "" : "  ·  " + notice) + "\n";
            }
            return info;
        };
        rows.push_back(std::move(item));
    }
    emulators->setItems(std::move(rows));
#endif
}

void HomeView::openConsole(const emu::Console& console, bool animate) {
    main.turnTo(main.find("emulators"));
    go(consoles, consoles.find(console.slug), animate);
}

View* HomeView::makeConsole(const emu::Console& console, const std::string& selectRom) {
#if defined(EQX_EMU_UI)
    const emu::Console* target = &console;
    Room& room = consoles.rooms[consoles.find(console.slug)];
    if (!Emulators::installed(console)) {
        room.again = nullptr;
        auto* menu = new RoomMenu();
        const auto latest = Emulators::latest(console);
        const std::string hint =
            latest ? brls::getStr("emu/add_console_hint", emuSizeText(latest->size)) : "emu/not_installed"_i18n;
        menu->setItems({{"install", {"home/add_title"_i18n, hint}, "home/add_title"_i18n,
                         [target] { Emulators::install(*target); }, nullptr, [target] {
                             RoomInfo info;
                             info.placeholder = target->name;
                             info.facts = "emu/not_installed"_i18n;
                             info.text = brls::getStr("emu/roms_folder", emu::pathsFor(*target).roms);
                             return info;
                         }}});
        return menu;
    }

    auto* shelf = new ConsoleShelfView(console, selectRom);
    room.again = [shelf] { shelf->lookAgain(); };
    shelf->setNotice(Emulators::notice(console));
    shelf->moreItems = [this, target] {
        std::vector<OptionsSheet::Item> items;
        const auto latest = Emulators::latest(*target);
        if (Emulators::updateWaiting(*target) && latest)
            items.push_back({"emu/update"_i18n, [target] { Emulators::install(*target); }, "v" + latest->version});
        else
            items.push_back({"emu/check_update"_i18n, [target] { Emulators::install(*target); },
                             emuRunnerLine(*target)});
        // Snes9x runners before 1.1.0 ignore --video.
        const emu::ConsolePaths paths = emu::pathsFor(*target);
        const auto installed = emu::readInstalled(paths.installed);
        if (installed && (target->slug != "snes" || emu::compareVersions(installed->version, "1.1.0") >= 0))
            items.push_back({"emu/video/title"_i18n,
                             [this, target, paths] { presentWithHeader(this, makeEmuVideoView(*target, paths)); }});
        items.push_back({"emu/remove"_i18n, [target] { Emulators::remove(*target); }});
        return items;
    };
    return shelf;
#else
    return nullptr;
#endif
}

void HomeView::emulatorChanged(const emu::Console& console, bool open) {
#if defined(EQX_EMU_UI)
    fillEmulators();
    Room& room = consoles.rooms[consoles.find(console.slug)];
    auto* shelf = dynamic_cast<ConsoleShelfView*>(room.page);
    if (shelf)
        shelf->setNotice(Emulators::notice(console));
    if (room.page && (!shelf || !Emulators::installed(console))) {
        removePage(room);
        if (&room == &here())
            arrived = false;
    }
    if (open && !presenting)
        openConsole(console, true);
#endif
}

View* HomeView::makeSettings() {
    std::vector<RoomItem> items;
    for (const std::string& group : SettingsView::areas()) {
        const std::string key = "settings/groups/" + group;
        items.push_back({group, {brls::getStr(key + "/title"), brls::getStr(key + "/summary")}, "home/open"_i18n,
                         [this, group] { presentWithHeader(this, new SettingsView(group)); }, nullptr, [group] {
                             const Settings& s = Settings::instance();
                             RoomInfo info;
                             if (group == "area_streaming") {
                                 info.big = s.resolution() <= 0 ? "settings/resolution_native"_i18n
                                                                : std::to_string(s.resolution()) + "p";
                                 info.facts = std::to_string(s.fps()) + " FPS  ·  " +
                                              std::to_string(s.bitrate() / 1000) + " Mbps";
                             }
                             return info;
                         }});
    }
    items.push_back({"about", {"home/about"_i18n, brls::getStr("home/about_status", APP_VERSION)},
                     "home/open"_i18n,
                     [this] {
                         auto* about = new AboutTab();
                         about->getAppletFrameItem()->title = "home/about"_i18n;
                         presentWithHeader(this, about);
                     },
                     nullptr, [] {
                         RoomInfo info;
                         info.big = APP_VERSION;
                         info.text = "about/about"_i18n;
                         return info;
                     }});
    auto* menu = new RoomMenu();
    menu->setItems(std::move(items));
    main.rooms[main.find("settings")].again = [menu] { menu->refresh(); };
    return menu;
}

void HomeView::confirmExit() {
    auto* dialog = new Dialog("home/exit_message"_i18n);
    dialog->addButton("common/cancel"_i18n, [] {});
    dialog->addButton("home/exit"_i18n, [] { Application::quit(); });
    dialog->open();
}

// MARK: - From elsewhere

void HomeView::openHosts() {
    if (instance)
        instance->go(instance->hosts, 0, true);
}

void HomeView::closeHosts() {
    if (instance && instance->below)
        instance->goUp();
}

void HomeView::hostsChanged() {
    brls::sync([] {
        if (instance)
            instance->pcs.rebuild();
    });
}

void HomeView::streamEnded() {
    if (!instance)
        return;
    if (instance->favorites)
        instance->favorites->lookAgain();
    instance->pcs.refresh();
}

void HomeView::installedChanged() {
#if defined(EQX_EMU_UI)
    if (instance && instance->installed)
        instance->installed->load();
#endif
}

void HomeView::showDownload(const std::string& key) {
#if defined(EQX_EMU_UI)
    if (!instance)
        return;
    Floor& main = instance->main;
    Room& room = main.rooms[main.find("downloads")];
    instance->go(main, main.find("downloads"), true);
    instance->showPage(room);
    if (auto* page = dynamic_cast<DownloadsView*>(room.page))
        page->reveal(key);
#endif
}

void HomeView::hostAdded(const Host& host) {
    if (!instance)
        return;
    const auto show = [host] {
        if (!instance)
            return;
        instance->pcs.rebuild();
        const auto& hosts = Settings::instance().hosts();
        const auto at = std::find_if(hosts.begin(), hosts.end(), [&](const Host& saved) { return hosts_match(saved, host); });
        instance->pcs.choose(at == hosts.end() ? hosts.size() - 1 : at - hosts.begin());
        instance->go(instance->main, instance->main.find("pc"), true);
    };
    if (instance->presenting && instance->frame)
        instance->frame->popContentView(show);
    else
        show();
}

void HomeView::resumeConsole() {
#if defined(EQX_EMU_UI)
    const auto token = emu::takePendingResume();
    const emu::Console* console = token ? emu::findConsole(token->console) : nullptr;
    if (!console)
        return;
    if (token->origin == emu::Origin::Favorites) {
        go(main, main.find("home"), false);
        showPage(here());
        favorites->select(token->console, token->romFile);
        return;
    }
    // Removed meanwhile: its room says so.
    openConsole(*console, false);
    Room& room = here();
    removePage(room);
    if (Emulators::installed(*console)) {
        const auto make = room.make;
        room.make = [this, console, token] { return makeConsole(*console, token->romFile); };
        showPage(room);
        room.make = make;
    }
    // Once the app runs: launching closes it.
    if (token->play)
        brls::sync([console, file = token->romFile] {
            launchWhenCoversIdle(*console, emu::romEntryFor(emu::pathsFor(*console).roms, file), emu::Origin::Shelf,
                                 -1, std::make_shared<bool>(true), [] {});
        });
#endif
}

void HomeView::willAppear(bool resetState) {
    Box::willAppear(resetState);
    presenting = false;
    if (auto* applet = getAppletFrame()) {
        frame = applet;
        frame->setHeaderVisibility(Visibility::GONE);
    }
    if (!appeared) {
        appeared = true;
        // Back from a game: straight to its room.
        resumeConsole();
        return;
    }
    // Back from a game or a screen.
    pcs.refresh();
    if (arrived && here().again)
        here().again();
}

void HomeView::presentWithHeader(View* from, View* view) {
    AppletFrame* applet = from->getAppletFrame();
    if (!applet)
        return;
    if (instance && instance->frame == applet)
        instance->presenting = true;
    applet->setHeaderVisibility(Visibility::VISIBLE);
    applet->pushContentView(view);
}
