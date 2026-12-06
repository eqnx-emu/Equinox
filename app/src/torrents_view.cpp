//
//  torrents_view.cpp
//  Equinox
//

#include "torrents_view.hpp"

#if defined(EQX_EMU_UI)

#include "emu/PathUtf8.hpp"
#include "home_view.hpp"
#include "options_sheet.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <system_error>

using namespace brls;
using namespace brls::literals;

namespace {

namespace fs = std::filesystem;

constexpr auto kRefreshEvery = std::chrono::milliseconds(250);
const std::string kBetween = "  ·  ";

// "11,4 MB", in the unit that keeps the number short.
std::string sizeText(uint64_t bytes) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    for (; value >= 1000 && unit < 4; unit++)
        value /= 1000;
    std::string text = unit == 0 || value >= 100 ? fmt::format("{:.0f}", value) : fmt::format("{:.1f}", value);
    const size_t dot = text.find('.');
    if (dot != std::string::npos)
        text.replace(dot, 1, "emu/decimal_separator"_i18n);
    return text + " " + units[unit];
}

std::string speedText(uint64_t bps) { return brls::getStr("torrents/speed", sizeText(bps)); }

std::string peersText(uint32_t peers) {
    return brls::getStr(peers == 1 ? "torrents/peers_one" : "torrents/peers", peers);
}

int percentOf(const TorrentStatus& torrent) {
    if (torrent.state == TorrentState::Done)
        return 100;
    if (torrent.bytesTotal == 0)
        return 0;
    // 100 is for a finished one.
    return std::clamp(static_cast<int>(torrent.bytesDone * 100 / torrent.bytesTotal), 0, 99);
}

std::string percentText(const TorrentStatus& torrent) {
    return brls::getStr("downloads/percent", percentOf(torrent));
}

const char* stateKey(TorrentState state) {
    switch (state) {
    case TorrentState::Queued:
        return "queued";
    case TorrentState::Verifying:
        return "verifying";
    case TorrentState::Running:
        return "running";
    case TorrentState::Paused:
        return "paused";
    case TorrentState::Failed:
        return "failed";
    case TorrentState::Done:
        return "done";
    }
    return "queued";
}

std::string stateText(TorrentState state) {
    return brls::getStr(std::string("torrents/state/") + stateKey(state));
}

bool active(TorrentState state) {
    return state == TorrentState::Queued || state == TorrentState::Verifying || state == TorrentState::Running;
}

bool installing(const InstallStatus& install) {
    return install.state == InstallState::Queued || install.state == InstallState::Running;
}

std::string installStateText(const InstallStatus& install) {
    switch (install.state) {
    case InstallState::Queued:
        return "torrents/install/state/queued"_i18n;
    case InstallState::Running:
        return "torrents/install/state/running"_i18n;
    case InstallState::Done:
        return install.alreadyInstalled ? "torrents/install/state/already"_i18n
                                        : "torrents/install/state/done"_i18n;
    case InstallState::Failed:
        return "torrents/install/state/failed"_i18n;
    case InstallState::Interrupted:
        return "torrents/install/state/interrupted"_i18n;
    }
    return "";
}

int installPercent(const InstallStatus& install) {
    if (install.state == InstallState::Done)
        return 100;
    if (install.bytesTotal == 0)
        return 0;
    return std::clamp(static_cast<int>(install.bytesDone * 100 / install.bytesTotal), 0, 99);
}

std::string targetText(InstallTarget target) {
    return target == InstallTarget::Internal ? "torrents/install/internal"_i18n : "torrents/install/sd"_i18n;
}

// What a row says under its name: "Downloading · 61% · 5,2 MB/s · 4 peers",
// or, once it is being installed, "Installing · 43% · 12,1 MB/s".
std::string rowState(const TorrentStatus& torrent, const InstallStatus* install) {
    if (install) {
        std::string line = installStateText(*install);
        if (install->state == InstallState::Running || (installing(*install) && install->bytesDone > 0))
            line += kBetween + brls::getStr("downloads/percent", installPercent(*install));
        if (install->state == InstallState::Running && install->writeBps > 0)
            line += kBetween + speedText(install->writeBps);
        return line;
    }
    std::string line = stateText(torrent.state);
    if (torrent.state == TorrentState::Done)
        return line;
    if (torrent.bytesDone > 0 || active(torrent.state))
        line += kBetween + percentText(torrent);
    if (torrent.state == TorrentState::Running)
        line += kBetween + speedText(torrent.downBps) + kBetween + peersText(torrent.peers);
    return line;
}

std::string refusalText(TorrentRefusal refusal) {
    switch (refusal) {
    case TorrentRefusal::NoTracker:
        return "torrents/refused/no_tracker"_i18n;
    case TorrentRefusal::PiecesTooLarge:
        return "torrents/refused/pieces"_i18n;
    case TorrentRefusal::TooManyFiles:
        return "torrents/refused/too_many_files"_i18n;
    case TorrentRefusal::NoFiles:
        return "torrents/refused/no_files"_i18n;
    case TorrentRefusal::Exists:
        return "torrents/refused/exists"_i18n;
    case TorrentRefusal::Queued:
        return "torrents/refused/queued"_i18n;
    case TorrentRefusal::NameTaken:
        return "torrents/refused/name_taken"_i18n;
    case TorrentRefusal::NotSaved:
        return "torrents/refused/not_saved"_i18n;
    default:
        return "torrents/refused/not_torrent"_i18n;
    }
}

void say(const std::string& message) {
    auto* dialog = new Dialog(message);
    dialog->addButton("hints/ok"_i18n, [] {});
    dialog->open();
}

void submit(const std::string& path, const TorrentInfo& info, const std::vector<uint32_t>& files) {
    const TorrentRefusal refusal =
        TorrentService::instance().submitTorrentFile(path, TorrentService::downloadsFolder(), files);
    if (refusal == TorrentRefusal::None)
        Application::notify(brls::getStr("torrents/added", info.name));
    else
        say(refusalText(refusal));
}

// The files of a torrent with several: each row turns one on or off, the
// first row queues the ones that are on.
void chooseFiles(const std::string& path, std::shared_ptr<const TorrentInfo> info,
                 std::shared_ptr<std::vector<bool>> chosen, size_t at) {
    std::vector<uint32_t> files;
    uint64_t bytes = 0;
    for (size_t i = 0; i < info->files.size(); i++) {
        if (!(*chosen)[i])
            continue;
        files.push_back(static_cast<uint32_t>(i));
        bytes += info->files[i].size;
    }
    const bool all = files.size() == info->files.size();

    std::vector<OptionsSheet::Item> items;
    items.push_back({brls::getStr("torrents/files/download", files.size(), info->files.size()),
                     [path, info, files] { submit(path, *info, files); }, sizeText(bytes), files.empty()});
    items.push_back({all ? "torrents/files/none"_i18n : "torrents/files/all"_i18n, [path, info, chosen, all] {
                         std::fill(chosen->begin(), chosen->end(), !all);
                         chooseFiles(path, info, chosen, 1);
                     }});
    for (size_t i = 0; i < info->files.size(); i++) {
        const bool on = (*chosen)[i];
        items.push_back({info->files[i].path,
                         [path, info, chosen, i] {
                             (*chosen)[i] = !(*chosen)[i];
                             chooseFiles(path, info, chosen, i + 2);
                         },
                         sizeText(info->files[i].size) + kBetween +
                             (on ? "torrents/files/on"_i18n : "torrents/files/off"_i18n)});
    }
    OptionsSheet::open(info->name, std::move(items), at);
}

// A .torrent picked from the folder: straight to the queue, or through the
// choice of its files.
void add(const std::string& path) {
    auto info = std::make_shared<TorrentInfo>();
    const TorrentRefusal refusal = TorrentService::inspect(path, *info);
    if (refusal != TorrentRefusal::None) {
        say(refusalText(refusal));
        return;
    }
    if (info->files.size() < 2) {
        submit(path, *info, {});
        return;
    }
    chooseFiles(path, info, std::make_shared<std::vector<bool>>(info->files.size(), true), 0);
}

// The .nsp and .nsz files of a finished torrent that are on the card, in the
// order they install.
std::vector<std::string> packagesOf(const std::string& id) {
    std::vector<std::string> paths;
    for (const TorrentFile& file : TorrentService::instance().finishedFiles(id))
        if (InstallService::installable(file.path) && InstallService::sizeOf(file.path) > 0)
            paths.push_back(file.path);
    InstallService::order(paths);
    return paths;
}

uint64_t bytesOf(const std::vector<std::string>& paths) {
    uint64_t bytes = 0;
    for (const std::string& path : paths)
        bytes += InstallService::sizeOf(path);
    return bytes;
}

// Every file of a finished torrent that is on the card.
std::vector<std::string> downloadedOf(const std::string& id) {
    std::vector<std::string> paths;
    for (const TorrentFile& file : TorrentService::instance().finishedFiles(id))
        paths.push_back(file.path);
    return paths;
}

// The installed game stays; the torrent leaves the list with its files, and
// the folders they leave empty go too.
void deleteDownloaded(const InstallStatus& install) {
    const fs::path top = fs::path(emu::fromUtf8(TorrentService::downloadsFolder())).lexically_normal();
    std::error_code ec;
    for (const std::string& path : downloadedOf(install.id)) {
        fs::path at = fs::path(emu::fromUtf8(path)).lexically_normal();
        fs::remove_all(at, ec);
        for (at = at.parent_path(); at != top && at.has_relative_path() && fs::remove(at, ec);)
            at = at.parent_path();
    }
    InstallService::instance().remove(install.id);
    TorrentService::instance().clear(install.id);
}

void confirmDelete(const InstallStatus& install) {
    auto* confirm = new Dialog(
        brls::getStr("torrents/install/delete_message", install.name, sizeText(bytesOf(downloadedOf(install.id)))));
    confirm->addButton("torrents/install/delete_keep"_i18n, [] {});
    confirm->addButton("torrents/install/delete_confirm"_i18n, [install] { deleteDownloaded(install); });
    confirm->open();
}

void confirmCancelInstall(const InstallStatus& install) {
    auto* confirm = new Dialog(brls::getStr("torrents/install/cancel_message", install.name));
    confirm->addButton("torrents/install/keep"_i18n, [] {});
    confirm->addButton("torrents/install/cancel"_i18n,
                       [id = install.id] { InstallService::instance().remove(id); });
    confirm->open();
}

// Checked before anything is written: the packages have to fit, beside the
// download itself, which stays on the card until the user deletes it.
void startInstall(const TorrentStatus& torrent, const std::vector<std::string>& paths, InstallTarget target) {
    const uint64_t size = bytesOf(paths);
    const uint64_t need = size + (target == InstallTarget::Internal ? InstallService::kInternalMargin : 0);
    uint64_t free = 0;
    if (InstallService::instance().freeSpace(target, free) && free < need) {
        say(brls::getStr("torrents/install/no_space", targetText(target), sizeText(need), sizeText(free),
                         sizeText(size)));
        return;
    }
    if (!InstallService::instance().submit(torrent.id, torrent.name, paths, target))
        say("torrents/install/state/failed"_i18n);
}

void chooseTarget(const TorrentStatus& torrent, const std::vector<std::string>& paths) {
    std::vector<OptionsSheet::Item> items;
    for (InstallTarget target : {InstallTarget::SdCard, InstallTarget::Internal}) {
        uint64_t free = 0;
        const bool known = InstallService::instance().freeSpace(target, free);
        items.push_back({targetText(target), [torrent, paths, target] { startInstall(torrent, paths, target); },
                         known ? brls::getStr("torrents/install/free", sizeText(free)) : ""});
    }
    OptionsSheet::open(brls::getStr("torrents/install/where", torrent.name), std::move(items));
}

} // namespace

TorrentsView::TorrentsView() {
    token = TorrentService::instance().subscribe([this](const TorrentEvent&) { stale = true; });
    installToken = InstallService::instance().subscribe([this](const InstallEvent&) { stale = true; });

    registerAction("downloads/action/cancel"_i18n, BUTTON_X, [this](View*) {
        if (const TorrentStatus* torrent = selectedTorrent()) {
            const InstallStatus* install = installOf(torrent->id);
            if (install && installing(*install)) {
                confirmCancelInstall(*install);
            } else if (torrent->state == TorrentState::Done) {
                // An interrupted installation is cleaned up as it goes.
                InstallService::instance().remove(torrent->id);
                TorrentService::instance().clear(torrent->id);
            } else {
                confirmCancel(*torrent);
            }
        }
        return true;
    });
    registerAction("downloads/pause_all"_i18n, BUTTON_Y, [this](View*) {
        if (resumesAll())
            TorrentService::instance().resumePaused();
        else
            TorrentService::instance().pauseAll();
        fill();
        return true;
    });
    registerAction("torrents/add"_i18n, BUTTON_RT, [this](View*) {
        openAdd();
        return true;
    });
    onMove = [this] { applyActions(); };
    fill();
}

TorrentsView::~TorrentsView() {
    TorrentService::instance().unsubscribe(token);
    InstallService::instance().unsubscribe(installToken);
}

void TorrentsView::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                        FrameContext* ctx) {
    if (stale && Clock::now() - last >= kRefreshEvery)
        fill();
    RoomMenu::draw(vg, x, y, width, height, style, ctx);
}

const TorrentStatus* TorrentsView::selectedTorrent() const {
    for (const TorrentStatus& torrent : shown)
        if (torrent.id == selected())
            return &torrent;
    return nullptr;
}

const InstallStatus* TorrentsView::installOf(const std::string& id) const {
    const auto it = installs.find(id);
    return it == installs.end() ? nullptr : &it->second;
}

bool TorrentsView::resumesAll() const {
    const auto is = [this](auto&& test) { return std::any_of(shown.begin(), shown.end(), test); };
    return !is([](const TorrentStatus& t) { return active(t.state); }) &&
           is([](const TorrentStatus& t) { return t.state == TorrentState::Paused; });
}

void TorrentsView::applyActions() {
    const TorrentStatus* torrent = selectedTorrent();
    const bool anyActive =
        std::any_of(shown.begin(), shown.end(), [](const TorrentStatus& t) { return active(t.state); });
    updateActionHint(BUTTON_Y, resumesAll() ? "downloads/resume_all"_i18n : "downloads/pause_all"_i18n);
    setActionAvailable(BUTTON_Y, resumesAll() || anyActive);
    const InstallStatus* install = torrent ? installOf(torrent->id) : nullptr;
    updateActionHint(BUTTON_X, install && installing(*install)                  ? "torrents/install/cancel"_i18n
                               : torrent && torrent->state == TorrentState::Done ? "torrents/remove"_i18n
                                                                                 : "downloads/action/cancel"_i18n);
    setActionAvailable(BUTTON_X, torrent != nullptr);
}

void TorrentsView::confirmCancel(const TorrentStatus& torrent) {
    auto* confirm = new Dialog(brls::getStr("torrents/cancel_message", torrent.name));
    confirm->addButton("torrents/keep"_i18n, [] {});
    confirm->addButton("downloads/action/cancel"_i18n,
                       [id = torrent.id] { TorrentService::instance().cancel(id); });
    confirm->open();
}

// A list, so that what a finished download can become (installing it, for
// one) is one more row here.
void TorrentsView::openFinished(const TorrentStatus& torrent) {
    std::vector<OptionsSheet::Item> items;
    InstallService& installer = InstallService::instance();
    const InstallStatus* install = installOf(torrent.id);
    const std::string id = torrent.id;
    if (install && installing(*install)) {
        const InstallStatus now = *install;
        items.push_back({"torrents/install/cancel"_i18n, [now] { confirmCancelInstall(now); }});
        OptionsSheet::open(torrent.name, std::move(items));
        return;
    }
    if (install && install->state == InstallState::Interrupted) {
        items.push_back({"torrents/install/resume"_i18n, [id] { InstallService::instance().retry(id); }});
        items.push_back({"torrents/install/clean"_i18n, [id] { InstallService::instance().remove(id); },
                         "torrents/install/clean_sub"_i18n});
    } else if (install && install->state == InstallState::Failed) {
        items.push_back({"torrents/install/again"_i18n, [id] { InstallService::instance().retry(id); }});
    } else {
        // Only .nsp and .nsz: without one, there is nothing to install here.
        const std::vector<std::string> paths = packagesOf(id);
        if (!paths.empty())
            items.push_back({"torrents/install/action"_i18n, [torrent, paths] { chooseTarget(torrent, paths); },
                             sizeText(bytesOf(paths))});
    }
    if (install && install->state == InstallState::Done) {
        const InstallStatus done = *install;
        items.push_back({"torrents/install/delete"_i18n, [done] { confirmDelete(done); },
                         brls::getStr("torrents/install/delete_sub", sizeText(bytesOf(downloadedOf(done.id))))});
    }
    items.push_back({"torrents/remove"_i18n,
                     [id, &installer] {
                         installer.remove(id);
                         TorrentService::instance().clear(id);
                     },
                     "torrents/remove_sub"_i18n});
    OptionsSheet::open(torrent.name, std::move(items));
}

void TorrentsView::openAdd() {
    const std::string folder = TorrentService::torrentsFolder();
    std::error_code ec;
    fs::create_directories(emu::fromUtf8(folder), ec);
    std::vector<std::string> names;
    for (fs::directory_iterator it(emu::fromUtf8(folder), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& file = it->path();
        std::string extension = emu::toUtf8(file.extension());
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".torrent" && it->is_regular_file(ec))
            names.push_back(emu::toUtf8(file.filename()));
    }
    if (names.empty()) {
        say(brls::getStr("torrents/add_empty", folder));
        return;
    }
    std::sort(names.begin(), names.end());
    std::vector<OptionsSheet::Item> items;
    for (const std::string& name : names)
        items.push_back({name.substr(0, name.size() - 8), [path = folder + "/" + name] { add(path); }});
    OptionsSheet::open("torrents/add"_i18n, std::move(items));
}

void TorrentsView::fill() {
    stale = false;
    last = Clock::now();
    shown = TorrentService::instance().snapshot();
    installs.clear();
    for (InstallStatus& install : InstallService::instance().snapshot())
        installs[install.id] = std::move(install);

    size_t running = 0, queued = 0, paused = 0;
    for (const TorrentStatus& torrent : shown) {
        if (torrent.state == TorrentState::Queued)
            queued++;
        else if (active(torrent.state))
            running++;
        else if (torrent.state == TorrentState::Paused)
            paused++;
    }
    top.clear();
    const auto count = [this](const char* key, size_t n) {
        if (n > 0)
            top += (top.empty() ? "" : kBetween) + brls::getStr(key, n);
    };
    count("torrents/summary/running", running);
    count("torrents/summary/queued", queued);
    count("torrents/summary/paused", paused);

    std::vector<RoomItem> rows;
    for (const TorrentStatus& torrent : shown) {
        const TorrentState state = torrent.state;
        const std::string id = torrent.id;
        std::string hint = "downloads/action/resume"_i18n;
        if (active(state))
            hint = "downloads/action/pause"_i18n;
        else if (state == TorrentState::Failed)
            hint = "torrents/retry"_i18n;
        else if (state == TorrentState::Done)
            hint = "torrents/options"_i18n;
        const InstallStatus* install = installOf(id);
        const bool installFailed = install && install->state == InstallState::Failed;
        if (installFailed)
            hint = "torrents/retry"_i18n;
        rows.push_back({id,
                        {torrent.name, rowState(torrent, install)},
                        hint,
                        [this, torrent, installFailed] {
                            TorrentService& service = TorrentService::instance();
                            if (installFailed) {
                                InstallService::instance().retry(torrent.id);
                                return;
                            }
                            if (torrent.state == TorrentState::Done) {
                                openFinished(torrent);
                                return;
                            }
                            if (active(torrent.state))
                                service.pause(torrent.id);
                            else
                                service.resume(torrent.id);
                            fill();
                        },
                        nullptr,
                        [this, id] { return infoOf(id); }});
    }
    const std::string folder = TorrentService::torrentsFolder();
    rows.push_back({"add", {"torrents/add"_i18n}, "", [this] { openAdd(); }, nullptr, [this, folder] {
                        RoomInfo info;
                        if (shown.empty())
                            info.placeholder = "torrents/empty_title"_i18n;
                        info.text = brls::getStr("torrents/add_body", folder, TorrentService::downloadsFolder());
                        return info;
                    }});
    setItems(std::move(rows));
    applyActions();
}

RoomInfo TorrentsView::infoOf(const std::string& id) const {
    RoomInfo info;
    for (const TorrentStatus& torrent : shown) {
        if (torrent.id != id)
            continue;
        if (const InstallStatus* install = installOf(id)) {
            // The installation, not the download: no network graph.
            info.big = brls::getStr("downloads/percent", installPercent(*install));
            info.progress = installPercent(*install) / 100.0f;
            info.facts = installStateText(*install);
            if (install->state == InstallState::Running && install->writeBps > 0)
                info.facts += kBetween + speedText(install->writeBps);
            const auto line = [&info](const std::string& name, const std::string& value) {
                info.text += (info.text.empty() ? "" : "\n") + name + ": " + value;
            };
            if (install->state == InstallState::Failed)
                line("torrents/tile/error"_i18n, install->error);
            line("torrents/install/tile/target"_i18n, targetText(install->target));
            if (install->paths.size() > 1)
                line("torrents/install/tile/package"_i18n,
                     brls::getStr("torrents/of",
                                  std::min<size_t>(install->packagesDone + 1, install->paths.size()),
                                  install->paths.size()));
            line("torrents/tile/size"_i18n,
                 brls::getStr("torrents/of", sizeText(install->bytesDone), sizeText(install->bytesTotal)));
            line("torrents/tile/dest"_i18n, torrent.dest);
            return info;
        }
        info.big = percentText(torrent);
        info.progress = percentOf(torrent) / 100.0f;
        info.facts = stateText(torrent.state);
        if (torrent.state == TorrentState::Running || torrent.state == TorrentState::Verifying) {
            const TorrentSpeedHistory::Samples speeds = TorrentService::instance().speedHistory(id);
            info.graph.assign(speeds.begin(), speeds.end());
            info.graphPeak =
                brls::getStr("torrents/peak", speedText(*std::max_element(speeds.begin(), speeds.end())));
        }
        if (torrent.state == TorrentState::Running)
            info.facts += kBetween + speedText(torrent.downBps) + kBetween + peersText(torrent.peers);

        const auto line = [&info](const std::string& name, const std::string& value) {
            info.text += (info.text.empty() ? "" : "\n") + name + ": " + value;
        };
        if (torrent.state == TorrentState::Paused)
            line("torrents/tile/reason"_i18n, torrent.pause == TorrentPause::DiskFull
                                                  ? "torrents/reason/disk"_i18n
                                                  : "torrents/reason/user"_i18n);
        if (torrent.state == TorrentState::Failed)
            line("torrents/tile/error"_i18n, torrent.error);
        std::string size = brls::getStr("torrents/of", sizeText(torrent.bytesDone), sizeText(torrent.bytesTotal));
        if (torrent.filesTotal > 1)
            size += kBetween + brls::getStr("torrents/files_chosen", torrent.filesChosen, torrent.filesTotal);
        line("torrents/tile/size"_i18n, size);
        line("torrents/tile/pieces"_i18n, brls::getStr("torrents/of", torrent.piecesDone, torrent.piecesTotal));
        line("torrents/tile/dest"_i18n, torrent.dest);
    }
    return info;
}

// MARK: - Full card

void watchTorrentDiskStops() {
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    // Said once, until a torrent runs again after the user freed space.
    auto said = std::make_shared<bool>(false);
    // Never unsubscribed: it lives as long as the app.
    TorrentService::instance().subscribe([said](const TorrentEvent& event) {
        if (event.status.state == TorrentState::Running) {
            *said = false;
            return;
        }
        if (event.removed || event.status.pause != TorrentPause::DiskFull || *said)
            return;
        *said = true;
        Application::notify("torrents/disk_paused"_i18n);
    });
}

// MARK: - Installations

void watchInstalls() {
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    // Never unsubscribed: it lives as long as the app.
    InstallService::instance().subscribe([](const InstallEvent& event) {
        const InstallStatus& install = event.status;
        if (event.removed)
            return;
        if (install.state == InstallState::Failed) {
            Application::notify(brls::getStr("torrents/install/failed_notice", install.name));
            return;
        }
        if (install.state != InstallState::Done)
            return;
        HomeView::installedChanged();
        if (install.alreadyInstalled) {
            say(brls::getStr("torrents/install/already_message", install.name));
            return;
        }
        // Keeping them is the first button: the one a hurried A presses.
        auto* offer = new Dialog(
            brls::getStr("torrents/install/done_message", install.name, sizeText(bytesOf(install.paths))));
        offer->addButton("torrents/install/delete_keep"_i18n, [] {});
        offer->addButton("torrents/install/delete_confirm"_i18n, [install] { deleteDownloaded(install); });
        offer->open();
    });
}

void offerInterruptedInstalls() {
    std::vector<InstallStatus> left;
    for (const InstallStatus& install : InstallService::instance().snapshot())
        if (install.state == InstallState::Interrupted)
            left.push_back(install);
    if (left.empty())
        return;
    std::string names;
    for (const InstallStatus& install : left)
        names += (names.empty() ? "" : ", ") + install.name;
    const auto each = [left](void (InstallService::*what)(const std::string&)) {
        return [left, what] {
            for (const InstallStatus& install : left)
                (InstallService::instance().*what)(install.id);
        };
    };
    auto* offer = new Dialog(brls::getStr("torrents/install/interrupted_message", names));
    offer->addButton("torrents/install/resume"_i18n, each(&InstallService::retry));
    offer->addButton("torrents/install/clean"_i18n, each(&InstallService::remove));
    offer->addButton("torrents/install/later"_i18n, [] {});
    offer->open();
}

#endif // EQX_EMU_UI
