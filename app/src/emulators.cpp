//
//  emulators.cpp
//  Equinox
//

#include "emulators.hpp"

#if defined(EQX_EMU_UI)

#include "download_service.hpp"
#include "transfers.hpp"
#include "emu/CoverStore.hpp"
#include "emu/PathUtf8.hpp"
#include "emu/RomScan.hpp"
#include "emu/RunnerInstaller.hpp"
#include "helper.hpp"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <filesystem>
#include <fmt/core.h>
#include <map>
#include <memory>

using namespace brls;
using namespace brls::literals;

namespace {
Emulators::Listener listener;

void tell(const emu::Console& console, Emulators::Event event) {
    if (listener)
        listener(console, event);
}

// Latest manifest seen per console (update check or install), kept while
// the app runs: the "Add" choice shows its size, the cards their update.
std::map<std::string, emu::Manifest>& latestManifests() {
    static std::map<std::string, emu::Manifest> manifests;
    return manifests;
}

std::atomic<bool> checkingUpdates{false};

// One install per console, from the manifest request to the end of its
// task. The dialog is only a view of it: "Continue in background" closes
// it while the task goes on, and the Add choice opens it again. UI thread
// only.
struct RunnerInstall {
    const emu::Console* console = nullptr;
    bool first = false;
    bool quiet = false; // one of updateAll's: its notice speaks for all
    bool paused = false; // by a full card
    bool submitted = false;
    bool cancelled = false; // Cancel while the manifest was being fetched
    std::string title, prefix, line;
    Dialog* dialog = nullptr; // the open view, or null
    Label* text = nullptr;
};

std::map<std::string, std::shared_ptr<RunnerInstall>>& runnerInstalls() {
    static std::map<std::string, std::shared_ptr<RunnerInstall>> installs;
    return installs;
}

// What updateAll found so far. UI thread only.
struct UpdateRound {
    size_t asking = 0;
    bool offline = true; // nobody answered
    std::vector<std::string> loading, silent, old;
};
UpdateRound updateRound;
std::vector<std::string> failedUpdates; // downloads of it that did not work

std::string joined(const std::vector<std::string>& names) {
    std::string line;
    for (const std::string& name : names)
        line += (line.empty() ? "" : ", ") + name;
    return line;
}

// Translated reason for a failed install; curl's text only adds detail.
std::string runnerErrorText(emu::RunnerError code, const std::string& detail) {
    switch (code) {
    case emu::RunnerError::Network:
        return detail.empty() ? "emu/error_network"_i18n
                              : "emu/error_network"_i18n + "\n(" + detail + ")";
    case emu::RunnerError::Disk:
        return "emu/error_disk"_i18n;
    case emu::RunnerError::BadManifest:
        return "emu/error_manifest"_i18n;
    case emu::RunnerError::WrongConsole:
        return "emu/error_console"_i18n;
    case emu::RunnerError::Folders:
        return "emu/error_folders"_i18n;
    case emu::RunnerError::Mismatch:
        return "emu/error_mismatch"_i18n;
    case emu::RunnerError::Move:
        return "emu/error_move"_i18n;
    case emu::RunnerError::WriteInstalled:
        return "emu/error_installed"_i18n;
    default:
        return detail;
    }
}

// A first install's files land before its task ends: the games wait.
bool firstInstallRunning(const emu::Console& console) {
    auto install = runnerInstalls().find(console.slug);
    return install != runnerInstalls().end() && install->second->first &&
           DownloadService::instance().active(emu::runnerId(console.slug));
}

bool isInstalled(const emu::Console& console) {
    if (firstInstallRunning(console))
        return false;
    const emu::ConsolePaths paths = emu::pathsFor(console);
    std::error_code ec;
    return std::filesystem::is_regular_file(emu::fromUtf8(paths.runner), ec) &&
           emu::readInstalled(paths.installed).has_value();
}

// The dialog is freed once closed: a pressed button only lets go of it in
// its callback, after the fade-out, so isDialogClosing covers the fade.
bool installDialogOpen(const RunnerInstall& install) {
    return install.dialog && !isDialogClosing(install.dialog);
}

void setInstallLine(RunnerInstall& install, const std::string& line) {
    install.line = line;
    if (installDialogOpen(install))
        install.text->setText(line);
}

// Closes the view if it is open, then runs `then` (an error, the shelf).
void closeInstallDialog(RunnerInstall& install, std::function<void()> then) {
    if (!then)
        then = [] {};
    Dialog* dialog = install.dialog;
    const bool open = installDialogOpen(install);
    install.dialog = nullptr;
    install.text = nullptr;
    if (open)
        dialog->close(then);
    else
        then();
}

// The user's Cancel: drops the task and what it downloaded.
void cancelInstall(const std::string& slug) {
    auto found = runnerInstalls().find(slug);
    if (found == runnerInstalls().end())
        return; // it ended meanwhile
    const std::shared_ptr<RunnerInstall> install = found->second;
    runnerInstalls().erase(found);
    if (!install->submitted) {
        install->cancelled = true;
        return;
    }
    DownloadService& service = DownloadService::instance();
    const std::string id = emu::runnerId(slug);
    service.cancel(id);
    // While the worker still runs it, the runner removes the .part itself.
    if (!service.active(id))
        emu::discardRunnerDownload(*install->console);
}

void showInstallDialog(const std::shared_ptr<RunnerInstall>& install) {
    const std::string slug = install->console->slug;
    // Lets go of the view, unless another one replaced it meanwhile.
    auto self = std::make_shared<Dialog*>(nullptr);
    auto release = [slug, self] {
        auto found = runnerInstalls().find(slug);
        if (found != runnerInstalls().end() && found->second->dialog == *self) {
            found->second->dialog = nullptr;
            found->second->text = nullptr;
        }
    };
    Label* text = nullptr;
    Dialog* dialog = createLoadingDialog(
        install->line,
        [slug, release] {
            release();
            cancelInstall(slug);
        },
        &text, release);
    *self = dialog;
    install->dialog = dialog;
    install->text = text;
    dialog->open();
}

// The runner each console installs, as people know it.
std::string runnerName(const std::string& id) {
    if (id == "snes9x")
        return "Snes9x";
    if (id == "mgba")
        return "mGBA";
    if (id == "gambatte")
        return "Gambatte";
    if (id == "fceumm")
        return "FCEUmm";
    if (id == "pcsx-rearmed")
        return "PCSX ReARMed";
    if (id == "genesis-plus-gx")
        return "Genesis Plus GX";
    return id;
}

std::string runnerIdFor(const emu::Console& console) {
    if (console.slug == "snes")
        return "snes9x";
    if (console.slug == "gba")
        return "mgba";
    if (console.slug == "gbc")
        return "gambatte";
    if (console.slug == "nes")
        return "fceumm";
    if (console.slug == "ps1")
        return "pcsx-rearmed";
    if (console.slug == "md" || console.slug == "sms" || console.slug == "gg")
        return "genesis-plus-gx";
    return console.slug;
}

void watchTasks();
void begin(const emu::Console& target, bool quiet);
} // namespace

std::string emuSizeText(uint64_t bytes) {
    std::string text = fmt::format("{:.1f}", bytes / 1000000.0);
    const std::string separator = "emu/decimal_separator"_i18n;
    const size_t dot = text.find('.');
    if (dot != std::string::npos)
        text.replace(dot, 1, separator);
    return text + " MB";
}

std::string emuRunnerName(const emu::Manifest& manifest) {
    return runnerName(manifest.id);
}

std::string emuScanNotice(size_t found) {
    if (found == 0)
        return "emu/scan_none"_i18n;
    return brls::getStr("emu/scan_done", found == 1
                                             ? "hosts/games_one"_i18n
                                             : brls::getStr("hosts/games_count", found));
}

std::string emuRunnerLine(const emu::Console& console) {
    return emuRunnerLine(console, emu::readInstalled(emu::pathsFor(console).installed));
}

std::string emuRunnerLine(const emu::Console& console, const std::optional<emu::Installed>& record) {
    std::string line = runnerName(runnerIdFor(console));
    if (record)
        line += "  ·  v" + record->version;
    return line;
}

void Emulators::listen(Listener next) { listener = std::move(next); }

bool Emulators::installed(const emu::Console& console) { return isInstalled(console); }

Emulators::Disk Emulators::readDisk(const emu::Console& console) {
    const emu::ConsolePaths paths = emu::pathsFor(console);
    std::error_code ec;
    Disk disk;
    disk.runner = std::filesystem::is_regular_file(emu::fromUtf8(paths.runner), ec);
    disk.record = emu::readInstalled(paths.installed);
    if (disk.runner && disk.record)
        disk.roms = emu::readRomCount(paths);
    return disk;
}

bool Emulators::installed(const emu::Console& console, const Disk& disk) {
    return !firstInstallRunning(console) && disk.runner && disk.record.has_value();
}

std::optional<emu::Manifest> Emulators::latest(const emu::Console& console) {
    const auto found = latestManifests().find(console.slug);
    return found == latestManifests().end() ? std::nullopt : std::optional<emu::Manifest>(found->second);
}

namespace {
emu::RunnerAction pending(const emu::Console& console, const std::optional<emu::Installed>& record) {
    const auto manifest = Emulators::latest(console);
    return manifest ? emu::decide(record, *manifest, console.protocol) : emu::RunnerAction::UpToDate;
}

emu::RunnerAction pending(const emu::Console& console) {
    return pending(console, emu::readInstalled(emu::pathsFor(console).installed));
}

std::string noticeFor(emu::RunnerAction action) {
    return action == emu::RunnerAction::Update              ? "emu/update_available"_i18n
           : action == emu::RunnerAction::NeedsNewerEquinox ? "emu/needs_newer_short"_i18n
                                                            : "";
}
} // namespace

bool Emulators::updateWaiting(const emu::Console& console) {
    return pending(console) == emu::RunnerAction::Update;
}

std::string Emulators::notice(const emu::Console& console) { return noticeFor(pending(console)); }

std::string Emulators::notice(const emu::Console& console, const Disk& disk) {
    return noticeFor(pending(console, disk.record));
}

void Emulators::install(const emu::Console& target) {
    watchTasks();
    auto found = runnerInstalls().find(target.slug);
    if (found != runnerInstalls().end()) {
        // Already under way: show it again. One a full card paused goes on.
        const std::shared_ptr<RunnerInstall> install = found->second;
        if (install->dialog)
            return;
        if (install->submitted)
            DownloadService::instance().resume(emu::runnerId(target.slug));
        showInstallDialog(install);
        return;
    }
    begin(target, false);
}

namespace {
// The last answer tells the user about all of them.
void answered(const emu::Console& console) {
    UpdateRound& round = updateRound;
    round.asking--;
    tell(console, Emulators::Event::Changed);
    if (round.asking > 0)
        return;
    if (round.offline) {
        showError("emu/error_network"_i18n);
        return;
    }
    std::string text;
    const auto add = [&text](const char* key, const std::vector<std::string>& names) {
        if (!names.empty())
            text += (text.empty() ? "" : "\n") + brls::getStr(key, joined(names));
    };
    add("emu/update_loading", round.loading);
    add("emu/update_silent", round.silent);
    add("emu/update_old", round.old);
    if (round.silent.empty() && round.old.empty())
        Application::notify(text.empty() ? "emu/update_none"_i18n : text);
    else
        showAlert(text);
}

void begin(const emu::Console& target, bool quiet) {
    auto install = std::make_shared<RunnerInstall>();
    install->console = &target;
    install->quiet = quiet;
    install->first = !isInstalled(target);
    install->title = brls::getStr(
        install->first ? "emu/installing" : "emu/updating", target.name);
    install->line = install->title;
    runnerInstalls()[target.slug] = install;
    if (!quiet)
        showInstallDialog(install);

    // Ends the install before it has a task.
    auto finish = [install](std::function<void()> then) {
        auto found = runnerInstalls().find(install->console->slug);
        if (found != runnerInstalls().end() && found->second == install)
            runnerInstalls().erase(found);
        closeInstallDialog(*install, std::move(then));
    };

    brls::async([install, finish] {
        const emu::Console* console = install->console;
        std::string error;
        emu::RunnerError code = emu::RunnerError::None;
        const std::optional<emu::Manifest> latest =
            emu::fetchLatest(*console, error, &code);
        // A first install ignores a stale installed.json left without its
        // runner.bin.
        const std::optional<emu::Installed> installed =
            install->first
                ? std::nullopt
                : emu::readInstalled(emu::pathsFor(*console).installed);
        const emu::RunnerAction action =
            latest ? emu::decide(installed, *latest, console->protocol)
                   : emu::RunnerAction::Install;

        brls::sync([install, finish, console, latest, code, error, action] {
            if (install->cancelled) {
                if (install->quiet)
                    answered(*console);
                return;
            }
            if (install->quiet) {
                UpdateRound& round = updateRound;
                round.offline &= !latest && code == emu::RunnerError::Network;
                if (latest)
                    latestManifests()[console->slug] = *latest;
                const bool newer = latest && action == emu::RunnerAction::Update;
                if (newer)
                    round.loading.push_back(console->name);
                else if (!latest)
                    round.silent.push_back(console->name);
                else if (action == emu::RunnerAction::NeedsNewerEquinox)
                    round.old.push_back(console->name);
                if (!newer) {
                    finish(nullptr);
                    answered(*console);
                    return;
                }
            }
            if (!latest) {
                finish([console, code, error] {
                    showError(brls::getStr("emu/install_error", console->name,
                                           runnerErrorText(code, error)));
                });
                return;
            }
            const emu::Manifest manifest = *latest;
            latestManifests()[console->slug] = manifest;

            switch (action) {
            case emu::RunnerAction::NeedsNewerEquinox:
                finish([] { showAlert("emu/needs_newer"_i18n); });
                return;
            case emu::RunnerAction::UpToDate:
                finish([console] {
                    Application::notify("emu/up_to_date"_i18n);
                    tell(*console, Emulators::Event::Changed);
                });
                return;
            default:
                break;
            }

            // "Snes9x · v1.0.0 · 11,4 MB · 62%"
            install->prefix = emuRunnerName(manifest) + "  ·  v" +
                              manifest.version + "  ·  " +
                              emuSizeText(manifest.size) + "  ·  ";
            setInstallLine(*install,
                           install->title + "\n" + install->prefix + "0%");
            install->submitted = true;
            DownloadService::instance().submit(
                emu::runnerTask(*console, manifest));
            if (install->quiet)
                answered(*console);
        });
    });
}

// Once the last of updateAll's downloads ended: the ones that did not work.
void tellFailed() {
    if (failedUpdates.empty())
        return;
    for (const auto& [slug, install] : runnerInstalls())
        if (install->quiet && !install->paused)
            return;
    showError(brls::getStr("emu/update_failed", joined(failedUpdates)));
    failedUpdates.clear();
}

void watchTasks() {
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    // Never unsubscribed: an install outlives every screen.
    DownloadService::instance().subscribe([](const DlEvent& event) {
        const std::string prefix = emu::runnerId("");
        if (event.id.rfind(prefix, 0) != 0)
            return;
        auto found = runnerInstalls().find(event.id.substr(prefix.size()));
        if (found == runnerInstalls().end()) {
            // Cancel pressed during the hash check or the swap: the runner
            // was installed all the same, and the cards follow the SD card.
            if (event.state == emu::DlState::Done &&
                event.result == emu::DlResult::Done)
                if (const emu::Console* console =
                        emu::findConsole(event.id.substr(prefix.size())))
                    tell(*console, Emulators::Event::Changed);
            return;
        }
        const std::shared_ptr<RunnerInstall> install = found->second;
        const emu::Console* console = install->console;
        auto showFailure = [console](emu::RunnerError code,
                                     const std::string& error) {
            return std::function<void()>([console, code, error] {
                showError(brls::getStr("emu/install_error", console->name,
                                       runnerErrorText(code, error)));
            });
        };

        switch (event.state) {
        case emu::DlState::Running: {
            install->paused = false;
            const int percent =
                std::clamp((int)(event.progress * 100), 0, 100);
            setInstallLine(*install, install->title + "\n" + install->prefix +
                                         std::to_string(percent) + "%");
            break;
        }
        case emu::DlState::Queued:
            // Waits to try again; the percent comes back when it does.
            if (event.result == emu::DlResult::Transient)
                setInstallLine(*install,
                               install->title + "\n" + "emu/retrying"_i18n);
            break;
        case emu::DlState::Paused:
            // A full card paused everything; the Add choice resumes this one.
            // The downloads say it once for all of them.
            install->paused = event.result == emu::DlResult::Disk;
            if (install->paused)
                closeInstallDialog(*install, install->quiet ? tellFailed : showFailure(emu::RunnerError::Disk, ""));
            tell(*console, Emulators::Event::Changed);
            break;
        case emu::DlState::Failed: {
            runnerInstalls().erase(found);
            // Out of the queue, so the next install starts a new task; the
            // .part of a network failure stays for it.
            DownloadService::instance().cancel(event.id);
            const emu::RunnerError code = event.install
                                              ? event.install->code
                                              : emu::RunnerError::BadManifest;
            if (install->quiet) {
                failedUpdates.push_back(console->name);
                closeInstallDialog(*install, tellFailed);
                tell(*console, Emulators::Event::Changed);
                break;
            }
            closeInstallDialog(
                *install,
                showFailure(code, event.install ? event.install->error : ""));
            break;
        }
        case emu::DlState::Done: {
            runnerInstalls().erase(found);
            if (event.result != emu::DlResult::Done) {
                closeInstallDialog(*install, tellFailed); // cancelled
                tell(*console, Emulators::Event::Changed);
                break;
            }
            // Installed, even if Cancel was pressed as it ended: the shelf
            // follows what is on the SD card.
            const bool background = !installDialogOpen(*install);
            const bool first = install->first, quiet = install->quiet;
            closeInstallDialog(*install, [console, first, quiet, background] {
                emu::ensureFolders(emu::pathsFor(*console));
                tell(*console, first && !background ? Emulators::Event::Opened
                                                    : Emulators::Event::Changed);
                if (quiet)
                    tellFailed();
                else if (background)
                    Application::notify(brls::getStr(
                        "emu/installed_background", console->name));
                else if (!first)
                    Application::notify("emu/updated"_i18n);
            });
            break;
        }
        }
    });
}
} // namespace

void Emulators::updateAll() {
    if (updateRound.asking > 0)
        return;
    watchTasks();
    updateRound = UpdateRound();
    std::vector<const emu::Console*> targets;
    for (const emu::Console& console : emu::consoles()) {
        if (!isInstalled(console))
            continue;
        const auto found = runnerInstalls().find(console.slug);
        if (found == runnerInstalls().end()) {
            targets.push_back(&console);
            continue;
        }
        // Already under way. One a full card paused goes on.
        if (found->second->submitted)
            DownloadService::instance().resume(emu::runnerId(console.slug));
        updateRound.loading.push_back(console.name);
        updateRound.offline = false;
    }
    if (targets.empty()) {
        if (!updateRound.loading.empty())
            Application::notify(brls::getStr("emu/update_loading", joined(updateRound.loading)));
        return;
    }
    updateRound.asking = targets.size();
    for (const emu::Console* console : targets)
        begin(*console, true);
    tell(*targets.front(), Event::Changed);
}

std::string Emulators::updateAllState(const std::vector<Disk>& disks) {
    if (updateRound.asking > 0)
        return "emu/update_looking"_i18n;
    for (const emu::DlGroup& group : DownloadService::instance().overview().groups)
        if (group.kind == emu::DlKind::Runner && group.running + group.queued > 0)
            return "emu/update_running"_i18n;
    const auto& all = emu::consoles();
    size_t waiting = 0;
    for (size_t i = 0; i < all.size() && i < disks.size(); i++)
        if (installed(all[i], disks[i]) && pending(all[i], disks[i].record) == emu::RunnerAction::Update)
            waiting++;
    return waiting == 0   ? ""
           : waiting == 1 ? "emu/update_one"_i18n
                          : brls::getStr("emu/update_many", waiting);
}

void Emulators::remove(const emu::Console& target) {
    const emu::Console* console = &target;
    auto* confirm =
        new Dialog(brls::getStr("emu/remove_message", target.name));
    confirm->addButton("common/cancel"_i18n, [] {});
    confirm->addButton("common/remove"_i18n, [console] {
        // An install still fetching its manifest would submit its task after
        // the removal and put the emulator back.
        auto pending = runnerInstalls().find(console->slug);
        if (pending != runnerInstalls().end()) {
            const std::shared_ptr<RunnerInstall> install = pending->second;
            runnerInstalls().erase(pending);
            install->cancelled = true;
            closeInstallDialog(*install, nullptr);
        }
        DownloadService& service = DownloadService::instance();
        for (emu::DlKind kind : {emu::DlKind::Runner, emu::DlKind::GameData,
                                 emu::DlKind::Cover})
            service.cancelGroup(console->slug, kind);
        auto remove = [console] {
            emu::removeRunner(*console);
            latestManifests().erase(console->slug);
            tell(*console, Event::Changed);
        };
        // A cancelled runner may still be writing in the emulator folder.
        if (!service.active(emu::runnerId(console->slug))) {
            remove();
            return;
        }
        service.suspend([remove] {
            remove();
            transfers::resumeAll();
        });
    });
    confirm->open();
}

void Emulators::checkUpdates() {
    if (checkingUpdates.exchange(true))
        return;

    // One request per launch: a console already checked in this run keeps
    // that answer.
    std::vector<const emu::Console*> targets;
    for (const emu::Console& console : emu::consoles())
        if (isInstalled(console) && !latestManifests().count(console.slug))
            targets.push_back(&console);
    if (targets.empty()) {
        checkingUpdates.store(false);
        return;
    }

    brls::async([targets] {
        for (const emu::Console* console : targets) {
            const emu::ConsolePaths paths = emu::pathsFor(*console);
            const auto installed = emu::readInstalled(paths.installed);
            const int64_t now = (int64_t)std::time(nullptr);
            if (!installed || !emu::shouldCheck(installed->lastCheck, now))
                continue;

            std::string error;
            const auto latest = emu::fetchLatest(*console, error);
            if (!latest)
                continue; // offline: tried again next time

            // Only an up to date runner waits a day for the next check: a
            // pending update (or "Update Equinox") is asked again on every
            // launch, so the card keeps showing it. Read again first: an
            // install may have replaced the file meanwhile.
            if (!DownloadService::instance().active(
                    emu::runnerId(console->slug))) {
                auto fresh = emu::readInstalled(paths.installed);
                if (fresh && emu::decide(fresh, *latest, console->protocol) ==
                                 emu::RunnerAction::UpToDate) {
                    fresh->lastCheck = now;
                    emu::writeInstalled(paths.installed, *fresh);
                }
            }

            const emu::Manifest manifest = *latest;
            brls::sync([console, manifest] {
                latestManifests()[console->slug] = manifest;
                tell(*console, Event::Changed);
            });
        }
        checkingUpdates.store(false);
    });
}

#endif // EQX_EMU_UI
