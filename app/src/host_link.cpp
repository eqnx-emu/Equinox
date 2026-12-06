//
//  host_link.cpp
//  Equinox
//

#include "host_link.hpp"

#include "PcGames.hpp"
#include "StreamWarning.hpp"
#include "capacity_test_view.hpp"
#include "download_service.hpp"
#include "helper.hpp"
#include "home_view.hpp"
#include "install_service.hpp"
#include "streaming_view.hpp"
#include "torrent_service.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr int64_t SNAPSHOT_TTL_US = 15 * 1000 * 1000;

PcGames& savedGames() {
    static PcGames games(Settings::instance().working_dir() + "/pc-games.json");
    return games;
}

void writeSavedGames() {
    brls::async([] { savedGames().save(); });
}
} // namespace

std::shared_ptr<HostLink> HostLink::make(const Host& host) {
    std::shared_ptr<HostLink> link(new HostLink(host));
    if (link->restoreSnapshot())
        return link;
    for (const App& game : savedGames().get(host))
        link->apps.push_back({game.name, game.app_id});
    link->known = link->remembered = !link->apps.empty();
    link->refresh();
    return link;
}

std::map<std::string, HostLink::Snapshot>& HostLink::snapshots() {
    static std::map<std::string, Snapshot> map;
    return map;
}

void HostLink::forgetSnapshot(const Host& host) { snapshots().erase(PcGames::keyOf(host)); }

void HostLink::saveSnapshot() {
    snapshots()[PcGames::keyOf(host)] = Snapshot{state, runningApp, apps, known, supports4K,
                                              (int64_t)getCPUTimeUsec()};
}

bool HostLink::restoreSnapshot() {
    auto it = snapshots().find(PcGames::keyOf(host));
    if (it == snapshots().end() ||
        (int64_t)getCPUTimeUsec() - it->second.takenAt > SNAPSHOT_TTL_US)
        return false;
    const Snapshot& snap = it->second;
    runningApp = snap.runningApp;
    apps = snap.apps;
    known = snap.known;
    supports4K = snap.supports4K;
    applyState(snap.state);
    return true;
}

void HostLink::refresh() {
    // willAppear can fire twice in a row (tab added, then activity shown);
    // one query at a time is enough.
    if (requestInFlight)
        return;
    requestInFlight = true;

    const auto generation = ++refreshGeneration;
    if (!online())
        applyState(HostState::FETCHING);

    std::weak_ptr<HostLink> self = weak_from_this();
    GameStreamClient::instance().connect(
        host, [this, self, generation](const GSResult<SERVER_DATA>& result) {
            if (self.expired())
                return;

            if (generation != this->refreshGeneration)
                return;
            requestInFlight = false;

            if (!result.isSuccess()) {
                remembered = false;
                paired = true;
                applyState(GameStreamClient::can_wake_up_host(this->host)
                               ? HostState::ASLEEP
                               : HostState::UNREACHABLE);
                saveSnapshot();
                return;
            }

            // PairStatus is only right over HTTPS, which also fails for other
            // reasons: the app list says whether the PC still accepts this
            // Switch, and the running game waits for it.
            const bool maybeUnpaired = !result.value().paired;
            const int currentGame = result.value().currentGame;
            supports4K = result.value().supports4K;
            if (currentGame == 0 || maybeUnpaired) {
                applyState(HostState::ONLINE);
            } else {
                runningApp = AppInfo{"", currentGame};
                applyState(HostState::RUNNING);
            }

            GameStreamClient::instance().user_picture(this->host, [this, self](const GSResult<Data>& result) {
                if (self.expired() || !result.isSuccess())
                    return;
                const Data& image = result.value();
                if (savedGames().setPicture(this->host, std::string((const char*)image.bytes(), image.size())))
                    changed();
            });

            // The app list gives the games, and the running one's name.
            GameStreamClient::instance().applist(
                this->host, [this, self, generation, currentGame, maybeUnpaired](
                                const GSResult<AppInfoList>& result) {
                    if (self.expired())
                        return;

                    if (generation != this->refreshGeneration)
                        return;

                    remembered = false;
                    if (result.isSuccess()) {
                        apps.clear();
                        for (const AppInfo& app : result.value())
                            if (!isHiddenApp(app.name))
                                apps.push_back(app);
                        known = true;
                        std::vector<App> games;
                        for (const AppInfo& app : apps)
                            games.push_back({app.name, app.app_id});
                        if (savedGames().set(this->host, games))
                            writeSavedGames();
                    } else {
                        known = false;
                    }
                    error = result.isSuccess() ? "" : result.error();
                    paired = result.isSuccess() || error != "error/not_paired"_i18n;
                    if (!paired) {
                        forgetSnapshot(this->host);
                        changed();
                        return;
                    }
                    if (maybeUnpaired && currentGame != 0 && state == HostState::ONLINE) {
                        runningApp = AppInfo{"", currentGame};
                        state = HostState::RUNNING;
                    }

                    if (currentGame == 0 || state != HostState::RUNNING) {
                        if (known)
                            saveSnapshot();
                        else
                            forgetSnapshot(this->host);
                        changed();
                        return;
                    }

                    std::string appName = "hosts/running_unknown"_i18n;
                    for (const AppInfo& app : apps)
                        if (app.app_id == currentGame)
                            appName = app.name;
                    runningApp.name = appName;
                    if (known)
                        saveSnapshot();
                    else
                        forgetSnapshot(this->host);
                    changed();
                });
        });
}

std::string HostLink::infoText() const {
    if (!known)
        return "";
    int favorites = 0;
    for (const AppInfo& app : apps)
        if (Settings::instance().is_favorite(host, app.app_id))
            favorites++;
    std::string text = apps.size() == 1 ? "hosts/games_one"_i18n
                                        : brls::getStr("hosts/games_count", apps.size());
    if (favorites > 0)
        text += "  ·  " + (favorites == 1 ? "hosts/favorites_one"_i18n
                                          : brls::getStr("hosts/favorites_count", favorites));
    if (supports4K)
        text += "  ·  4K";
    return text;
}

std::string HostLink::statusText() const {
    switch (state) {
    case HostState::FETCHING:
        return "hosts/status_fetching"_i18n;
    case HostState::ONLINE:
        return paired ? "hosts/status_online"_i18n : "hosts/status_unpaired"_i18n;
    case HostState::RUNNING:
        return "hosts/running_caption"_i18n + " " +
               (runningApp.name.empty() ? "hosts/running_loading"_i18n : runningApp.name);
    case HostState::ASLEEP:
        return "hosts/status_asleep"_i18n;
    case HostState::UNREACHABLE:
        return "hosts/status_unreachable"_i18n;
    }
    return "";
}

std::string HostLink::address() const {
    return GameStreamClient::instance().active_address(host);
}

std::string HostLink::picture() const { return savedGames().picture(host); }

void HostLink::applyState(HostState newState) {
    state = newState;
    changed();
}

namespace {
class StreamActivity : public Activity {
  public:
    using Activity::Activity;

    // Only when the stream closes: borealis tells the screen below nothing.
    void willDisappear(bool resetState) override {
        Activity::willDisappear(resetState);
        HomeView::streamEnded();
    }
};

void openStream(const Host& host, const AppInfo& app, bool onlyThis) {
    auto* frame = new AppletFrame(new StreamingView(host, app, onlyThis));
    frame->setBackground(ViewBackground::NONE);
    frame->setHeaderVisibility(brls::Visibility::GONE);
    frame->setFooterVisibility(brls::Visibility::GONE);
    Application::pushActivity(new StreamActivity(frame));
}

// "2 downloads will be paused...", for what runs now; empty when the stream
// opens without asking.
std::string pauseWarning() {
    const streamwarn::Active active =
        streamwarn::activeTransfers(DownloadService::instance().overview(), TorrentService::instance().snapshot(),
                                    InstallService::instance().snapshot());
    const bool one = active.downloads == 1;
    switch (streamwarn::warningFor(active, Settings::instance().warn_stream_pause())) {
    case streamwarn::Warning::None:
        return "";
    case streamwarn::Warning::Downloads:
        return one ? "streaming/pause_warning/download_one"_i18n
                   : brls::getStr("streaming/pause_warning/downloads", active.downloads);
    case streamwarn::Warning::Install:
        return "streaming/pause_warning/install"_i18n;
    case streamwarn::Warning::Both:
        return one ? "streaming/pause_warning/both_one"_i18n
                   : brls::getStr("streaming/pause_warning/both", active.downloads);
    }
    return "";
}
} // namespace

// Every stream the user opens by hand comes through here: the games of a PC,
// the favorites, a session that is resumed.
void HostLink::play(const Host& host, const AppInfo& app, bool onlyThis) {
    const std::string warning = pauseWarning();
    if (warning.empty()) {
        openStream(host, app, onlyThis);
        return;
    }
    const auto open = [host, app, onlyThis] { openStream(host, app, onlyThis); };
    // Going on is the first button: the one that has the focus.
    auto* dialog = new Dialog(warning);
    dialog->addButton("streaming/pause_warning/continue"_i18n, open);
    dialog->addButton("streaming/pause_warning/never"_i18n, [open] {
        Settings::instance().set_warn_stream_pause(false);
        Settings::instance().save();
        open();
    });
    dialog->addButton("common/cancel"_i18n, [] {});
    dialog->open();
}

void HostLink::resumeRunningApp() {
    if (runningApp.app_id == 0)
        return;

    play(host, runningApp);
}

void HostLink::wake() {
    if (!GameStreamClient::can_wake_up_host(host))
        return;

    const auto wakeRequestId = ++wakeRequestGeneration;
    canceledWakeRequestGeneration = 0;
    auto cancel = std::make_shared<std::atomic<bool>>(false);

    Label* loaderText = nullptr;
    Dialog* loader = createLoadingDialog(
        "host/wake_up_message"_i18n,
        [this, wakeRequestId, cancel] {
            cancel->store(true);
            if (wakeRequestGeneration == wakeRequestId)
                canceledWakeRequestGeneration = wakeRequestId;
        },
        &loaderText);
    loader->open();

    // Shows how long the PC has had to wake up, so a slow wake doesn't
    // look like a hang. Progress always arrives before the result, and the
    // dialog only closes on the result or on cancel.
    auto onProgress = [cancel, loaderText](int attempt, int total) {
        if (cancel->load())
            return;
        loaderText->setText(
            brls::getStr("host/wake_up_waiting", attempt, total));
    };

    std::weak_ptr<HostLink> self = weak_from_this();
    GameStreamClient::wake_up_host(
        host,
        [this, self, cancel, loader, wakeRequestId](
            const GSResult<bool>& result) {
            if (self.expired())
                return;

            if (cancel->load() || wakeRequestId != wakeRequestGeneration ||
                canceledWakeRequestGeneration == wakeRequestId ||
                isDialogClosing(loader))
                return;

            loader->close([this, result, wakeRequestId] {
                if (wakeRequestId != wakeRequestGeneration)
                    return;

                if (result.isSuccess())
                    refresh();
                else
                    showError("host/wake_up_error"_i18n);
            });
        },
        onProgress, cancel);
}

void HostLink::openCapacityTest() {
    if (online())
        CapacityTestView::open(host);
}

void HostLink::importSteamGames() {
    if (!online())
        return;

    Dialog* loader = createLoadingDialog("hosts/steam_importing"_i18n);
    loader->open();
    std::weak_ptr<HostLink> self = weak_from_this();
    GameStreamClient::instance().steam_import(
        host, [this, self, loader](const GSResult<SteamImportResult>& result) {
            if (self.expired())
                return;
            loader->close([this, result] {
                if (!result.isSuccess()) {
                    showError(result.error() == "not_supported"
                                  ? "hosts/steam_not_supported"_i18n
                                  : result.error());
                    return;
                }
                const SteamImportResult& r = result.value();
                if (!r.steamFound) {
                    showAlert("hosts/steam_not_found"_i18n);
                    return;
                }
                showAlert(brls::getStr("hosts/steam_import_result", r.added,
                                       r.removed, r.installed));
                // The game count and the library change.
                if (r.added > 0 || r.removed > 0)
                    refresh();
            });
        });
}

void HostLink::quitRunningApp() {
    if (state != HostState::RUNNING)
        return;

    auto* dialog =
        new Dialog("app_list/terminate_prefix"_i18n + runningApp.name +
                   "app_list/terminate_postfix"_i18n);
    dialog->addButton("common/cancel"_i18n, [] {});
    dialog->addButton("app_list/terminate"_i18n, [this, keep = shared_from_this()] {
        Dialog* loader = createLoadingDialog("hosts/quitting"_i18n);
        loader->open();
        std::weak_ptr<HostLink> self = weak_from_this();
        GameStreamClient::instance().quit(
            host, [this, self, loader](const GSResult<bool>& result) {
                if (self.expired())
                    return;
                loader->close([this, result] {
                    if (!result.isSuccess())
                        showError(result.error());
                    runningApp = AppInfo{"", 0};
                    refresh();
                });
            });
    });
    dialog->open();
}

void HostLink::rename() {
    const Host hostCopy = host;
    Application::getPlatform()->getImeManager()->openForText(
        [hostCopy](const std::string& text) {
            if (text.empty())
                return;
            Host renamed = hostCopy;
            renamed.hostname = text;
            Settings::instance().add_host(renamed);
            HomeView::hostsChanged();
        },
        "host/rename_title"_i18n, "", 60, hostCopy.hostname, 0);
}

namespace {
std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string::npos)
        return "";
    return s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

// Asks each address for its serverinfo, one after the other, until cancelled.
void probeAddresses(std::vector<std::string> left,
                    std::vector<AddressProbe> probes,
                    std::shared_ptr<bool> cancelled,
                    std::function<void(std::vector<AddressProbe>)> done) {
    if (*cancelled)
        return;
    if (left.empty()) {
        done(std::move(probes));
        return;
    }
    const std::string address = left.front();
    left.erase(left.begin());
    GameStreamClient::instance().connect(
        address, [left, probes, cancelled, done,
                  address](const GSResult<SERVER_DATA>& result) mutable {
            probes.push_back({address, result.isSuccess(),
                              result.isSuccess() ? result.value().mac : ""});
            probeAddresses(std::move(left), std::move(probes), std::move(cancelled),
                           std::move(done));
        });
}

void saveAddresses(const Host& host, const std::string& address,
                   const std::string& remoteAddress) {
    if (!Settings::instance().set_host_addresses(host, address,
                                                 remoteAddress)) {
        // Both empty is refused before: here the PC was removed meanwhile.
        showError("host/edit_gone"_i18n);
        return;
    }
    GameStreamClient::instance().forget_active_address(host);
    HostLink::forgetSnapshot(host);
    Host moved = host;
    moved.address = address;
    moved.remoteAddress = remoteAddress;
    if (savedGames().move(host, moved))
        writeSavedGames();
    HomeView::hostsChanged();
}

// Saves addresses the PC answered on with its own MAC; for any other answer,
// or none, the user decides.
void checkAndSave(const Host& host, const std::string& address,
                  const std::string& remoteAddress) {
    if (address.empty() && remoteAddress.empty()) {
        showError("host/edit_no_address"_i18n);
        return;
    }
    std::vector<std::string> fresh;
    for (const std::string& a : {address, remoteAddress})
        if (!a.empty() && !host.has_address(a))
            fresh.push_back(a);
    if (fresh.empty()) {
        saveAddresses(host, address, remoteAddress);
        return;
    }

    auto cancelled = std::make_shared<bool>(false);
    Dialog* loader = createLoadingDialog("host/edit_checking"_i18n,
                                         [cancelled] { *cancelled = true; });
    loader->open();
    probeAddresses(
        fresh, {}, cancelled,
        [host, address, remoteAddress, cancelled,
         loader](std::vector<AddressProbe> probes) {
            if (*cancelled || isDialogClosing(loader))
                return;
            const AddressCheck check = address_check(host.mac, probes);
            loader->close([host, address, remoteAddress, check] {
                if (check == AddressCheck::Same) {
                    saveAddresses(host, address, remoteAddress);
                    return;
                }
                auto* ask = new Dialog(check == AddressCheck::OtherPc
                                           ? "host/edit_other_pc"_i18n
                                           : "host/edit_no_answer"_i18n);
                ask->addButton("common/cancel"_i18n, [] {});
                ask->addButton("host/edit_save_anyway"_i18n,
                               [host, address, remoteAddress] {
                                   saveAddresses(host, address,
                                                 remoteAddress);
                               });
                ask->open();
            });
        });
}
}  // namespace

void HostLink::editConnection() {
    const Host hostCopy = host;
    Application::getPlatform()->getImeManager()->openForText(
        [hostCopy](const std::string& local) {
            const std::string address = trimmed(local);
            // The second keyboard opens after the first one has closed.
            brls::sync([hostCopy, address] {
                Application::getPlatform()->getImeManager()->openForText(
                    [hostCopy, address](const std::string& remote) {
                        checkAndSave(hostCopy, address, trimmed(remote));
                    },
                    "host/edit_remote_title"_i18n,
                    "host/edit_remote_hint"_i18n, 253,
                    hostCopy.remoteAddress, 0);
            });
        },
        "host/edit_local_title"_i18n, "host/edit_local_hint"_i18n, 253,
        hostCopy.address, 0);
}

void HostLink::remove() {
    const Host hostCopy = host;
    auto* confirm = new Dialog("host/remove_message"_i18n);
    confirm->addButton("common/cancel"_i18n, [] {});
    confirm->addButton("common/remove"_i18n, [hostCopy] {
        Settings::instance().remove_host(hostCopy);
        forgetSnapshot(hostCopy);
        if (savedGames().forget(hostCopy))
            writeSavedGames();
        HomeView::hostsChanged();
    });
    confirm->open();
}
