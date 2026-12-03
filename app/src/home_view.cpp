//
//  home_view.cpp
//  Equinox
//

#include "home_view.hpp"

#include "about_tab.hpp"
#include "favorites_view.hpp"
#include "look.hpp"
#include "room_frame.hpp"
#include "settings_view.hpp"

#if defined(EQX_EMU_UI)
#include "console_shelf_view.hpp"
#include "download_service.hpp"
#include "downloads_view.hpp"
#include "emu/EmuLauncher.hpp"
#include "emu_video_view.hpp"
#include "emulators.hpp"
#else
class DownloadsRefresh {};
#endif

#include <algorithm>
#include <cmath>
#include <ctime>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kSide = 64, kTabBase = 66, kTabSize = 36, kTabGap = 30, kTopHeight = 92;
constexpr float kTabButton = kHintSquare + kTabGap; // L and R, around the tabs
constexpr float kSwipe = 90;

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

HomeView::HomeView() {
    instance = this;
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    rooms.push_back({"pc", [this] { return new PcGamesView(pcs); }, nullptr});
    hosts = {"hosts", [this] { return new HostsView(pcs); }, nullptr};
#if defined(EQX_EMU_UI)
    for (const emu::Console& console : emu::consoles()) {
        const emu::Console* target = &console;
        rooms.push_back({console.slug, [this, target] { return makeConsole(*target); }, nullptr});
    }
#endif
    rooms.push_back({"favorites",
                     [this] { return favorites = new FavoritesView(); },
                     [this] {
                         favorites->getDetails()->back();
                         favorites->fill();
                     }});
#if defined(EQX_EMU_UI)
    rooms.push_back({"downloads", [] { return new DownloadsView(); }, nullptr});
    downloads = std::make_unique<DownloadsRefresh>([this] {
        const emu::DlOverview overview = DownloadService::instance().overview();
        float running = 0;
        for (const emu::DlGroup& group : overview.groups)
            if (group.running > 0)
                running = downloads->progressOf(group);
        downloadsProgress = overview.active() > 0 ? overview.progress(running) : -1;
    });
#endif
    rooms.push_back({"settings", [this] { return makeSettings(); }, nullptr});

    pcs.onChanged = [this] {
        if (auto* page = dynamic_cast<PcGamesView*>(rooms[0].page))
            page->fill();
        if (auto* page = dynamic_cast<HostsView*>(hosts.page))
            page->fill();
    };
    pcs.rebuild();

    const auto side = [this](ControllerButton button, int direction) {
        registerAction("", button, [this, direction](View*) {
            move(direction);
            return true;
        }, true, true, SOUND_FOCUS_CHANGE);
    };
    side(BUTTON_LB, -1);
    side(BUTTON_RB, 1);
    // Or the focus would go to the room next to this one.
    for (ControllerButton button : {BUTTON_NAV_LEFT, BUTTON_NAV_RIGHT})
        registerAction("", button, [](View*) { return true; }, true, true);
    registerAction("home/exit"_i18n, BUTTON_B, [this](View*) {
        if (below)
            setBelow(false);
        else
            confirmExit();
        return true;
    });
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
        if (status.state != GestureState::END || below)
            return;
        for (size_t i = 0; i < tabs.size(); i++)
            if (status.position.x >= tabs[i].first && status.position.x < tabs[i].second)
                go(i, true);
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
    if (instance == this)
        instance = nullptr;
}

View* HomeView::create() { return new HomeView(); }

// MARK: - Walking

size_t HomeView::at() const {
    const int count = (int)rooms.size();
    return (size_t)((goal % count + count) % count);
}

float HomeView::offset(size_t room) const {
    const float count = (float)rooms.size();
    float away = std::fmod((float)room - cam, count);
    if (away > count / 2)
        away -= count;
    if (away < -count / 2)
        away += count;
    return away;
}

size_t HomeView::find(const std::string& id) const {
    for (size_t i = 0; i < rooms.size(); i++)
        if (rooms[i].id == id)
            return i;
    return 0;
}

void HomeView::move(int direction) {
    if (below)
        return;
    leave();
    goal += direction;
    look::enter(here().id);
}

void HomeView::go(size_t room, bool animate) {
    if (room == at() && !below)
        return;
    leave();
    const int count = (int)rooms.size();
    int step = (int)room - (int)at();
    if (step > count / 2)
        step -= count;
    if (step < -count / 2)
        step += count;
    goal += step;
    below = false;
    if (!animate) {
        cam = (float)goal;
        depth = 0;
    }
    look::enter(here().id);
    updateActionHint(BUTTON_B, "home/exit"_i18n);
}

void HomeView::setBelow(bool down) {
    if (below == down)
        return;
    leave();
    below = down;
    look::enter(here().id);
    updateActionHint(BUTTON_B, down ? "home/back"_i18n : "home/exit"_i18n);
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
    if (emu::findConsole(room.id))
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
    look::spring(cam, camSpeed, (float)goal, 70, dt);
    look::spring(depth, depthSpeed, below ? 1.0f : 0.0f, 60, dt);
    const float left = std::fabs(cam - goal) + std::fabs(depth - (below ? 1 : 0));
    if (left < 0.0015f) {
        cam = (float)goal;
        depth = below ? 1 : 0;
    }

    // At rest the frame's own room is enough.
    if (left >= 0.0015f) {
        for (size_t i = 0; i < rooms.size(); i++) {
            const float away = offset(i) * look::kWidth;
            if (std::fabs(away) < look::kWidth && depth < 1)
                look::drawRoom(vg, rooms[i].id, x + away, y - depth * look::kHeight, -away * 0.35f);
        }
        if (depth > 0)
            look::drawRoom(vg, hosts.id, x, y + (1 - depth) * look::kHeight);
    }
    for (size_t i = 0; i < rooms.size(); i++) {
        const float away = offset(i);
        placePage(rooms[i], away * look::kWidth, -depth * look::kHeight, 1 - (std::fabs(away) + depth) * 9);
    }
    placePage(hosts, 0, (1 - depth) * look::kHeight, 1 - (1 - depth) * 9);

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
    const size_t near = (size_t)(((int)std::lround(cam) % (int)rooms.size() + (int)rooms.size()) % (int)rooms.size());
    const look::Colors colors = look::colorsOf(depth > 0.5f ? hosts.id : rooms[near].id);
    const NVGcolor ink = colors.ink;
    if (depth > 0)
        look::text(vg, "hosts/title"_i18n, x + kSide, y + kTabBase + (1 - depth) * look::kHeight, kTabSize,
                   look::titleFont(), a(look::colorsOf(hosts.id).ink));
    const std::string clock = clockText();
    const float clockWidth =
        look::text(vg, clock, x + look::kWidth - kSide, y + kTabBase, 26, look::boldFont(), a(ink), NVG_ALIGN_RIGHT);

    std::vector<std::string> names;
    float total = 0;
    for (const Room& room : rooms) {
        names.push_back(look::wallName(room.id));
        total += look::measure(vg, names.back(), kTabSize, look::titleFont()) + kTabGap;
    }
    const float scale = std::min(1.0f, (look::kWidth - 2 * kSide - clockWidth - 20 - 2 * kTabButton) / total);
    const float base = y + kTabBase - depth * look::kHeight;
    float tx = x + kSide;
    drawButton(vg, buttonName(BUTTON_LB), tx, base - 30, kHintSquare, a(ink), a(colors.floor));
    tx += kTabButton;
    tabs.clear();
    for (size_t i = 0; i < rooms.size(); i++) {
        const bool on = i == at();
        const float w = look::text(vg, names[i], tx, base, kTabSize * scale, look::titleFont(),
                                   a(look::fade(ink, on ? 1 : 0.55f)));
        if (on)
            look::rect(vg, tx, base + 9, w, 5, a(ink));
        if (rooms[i].id == "downloads" && downloadsProgress >= 0) {
            look::rect(vg, tx, base + 18, w, 4, a(look::fade(ink, 0.3f)));
            look::rect(vg, tx, base + 18, w * downloadsProgress, 4, a(ink));
        }
        tabs.emplace_back(tx - kTabGap * scale / 2, tx + w + kTabGap * scale / 2);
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

View* HomeView::makeConsole(const emu::Console& console, const std::string& selectRom) {
#if defined(EQX_EMU_UI)
    const emu::Console* target = &console;
    Room& room = rooms[find(console.slug)];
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
    const size_t index = find(console.slug);
    Room& room = rooms[index];
    auto* shelf = dynamic_cast<ConsoleShelfView*>(room.page);
    if (shelf)
        shelf->setNotice(Emulators::notice(console));
    if (room.page && (!shelf || !Emulators::installed(console))) {
        removePage(room);
        if (index == at() && !below)
            arrived = false;
    }
    if (open && !presenting)
        go(index, true);
#endif
}

View* HomeView::makeSettings() {
    std::vector<RoomItem> items;
    for (const std::string& group : SettingsView::groups()) {
        const std::string key = "settings/groups/" + group;
        items.push_back({group, {brls::getStr(key + "/title"), brls::getStr(key + "/summary")}, "home/open"_i18n,
                         [this, group] { presentWithHeader(this, new SettingsView(group)); }, nullptr, [group] {
                             const Settings& s = Settings::instance();
                             RoomInfo info;
                             if (group == "video") {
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
    rooms[find("settings")].again = [menu] { menu->refresh(); };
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
        instance->setBelow(true);
}

void HomeView::closeHosts() {
    if (instance)
        instance->setBelow(false);
}

void HomeView::openFavorites(int hostIndex) {
    if (!instance)
        return;
    instance->go(instance->find("favorites"), true);
    instance->showPage(instance->here());
    instance->favorites->showHost(hostIndex);
}

void HomeView::hostsChanged() {
    brls::sync([] {
        if (instance)
            instance->pcs.rebuild();
    });
}

void HomeView::streamEnded() {
    RoomDetails::endDive();
    if (instance)
        instance->pcs.refresh();
}

void HomeView::hostAdded() {
    if (!instance)
        return;
    const auto show = [] {
        if (!instance)
            return;
        instance->pcs.rebuild();
        instance->pcs.choose(Settings::instance().hosts().size() - 1);
        instance->go(0, true);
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
        go(find("favorites"), false);
        showPage(here());
        favorites->resume(*token);
        return;
    }
    // Removed meanwhile: its room says so.
    go(find(console->slug), false);
    Room& room = here();
    removePage(room);
    if (Emulators::installed(*console)) {
        const auto make = room.make;
        room.make = [this, console, token] { return makeConsole(*console, token->romFile); };
        showPage(room);
        room.make = make;
    }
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
