//
//  torrent_rows.cpp
//  Equinox
//

#include "torrent_rows.hpp"

#include "download_sheet.hpp"

#if defined(EQX_EMU_UI)

#include "LibraryBadge.hpp"
#include "LibraryCatalog.hpp"
#include "LibraryQuery.hpp"
#include "emu/PathUtf8.hpp"
#include "home_view.hpp"
#include "options_sheet.hpp"
#include "seeding.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <set>
#include <system_error>

using namespace brls;
using namespace brls::literals;

namespace {

namespace fs = std::filesystem;

const std::string kBetween = "  ·  ";

std::string sizeText(uint64_t bytes) { return torrentSizeText(bytes); }

} // namespace

std::string torrentSizeText(uint64_t bytes) {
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

namespace {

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
    case TorrentState::FetchingInfo:
        return "fetching";
    case TorrentState::Choosing:
        return "choosing";
    }
    return "queued";
}

std::string stateText(TorrentState state) {
    return brls::getStr(std::string("torrents/state/") + stateKey(state));
}

// What "pause" stops: also a magnet link asking for its file list.
bool active(TorrentState state) {
    return state == TorrentState::Queued || state == TorrentState::Verifying || state == TorrentState::Running ||
           state == TorrentState::FetchingInfo;
}

// Nothing was downloaded and nothing will be until the file list is known.
bool listless(TorrentState state) { return state == TorrentState::FetchingInfo || state == TorrentState::Choosing; }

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

// Installs as it downloads, and is not over: one row for both.
bool streaming(const TorrentStatus& torrent) { return torrent.stream && torrent.state != TorrentState::Done; }

// "Downloading and installing", or the state that stopped it.
std::string streamStateText(const TorrentStatus& torrent) {
    return active(torrent.state) ? "torrents/stream/state"_i18n : stateText(torrent.state);
}

// Its speed and peers, or that the install waits for bytes nobody sends.
std::string streamFacts(const TorrentStatus& torrent, const InstallStatus* install) {
    if (torrent.state != TorrentState::Running && torrent.state != TorrentState::Verifying)
        return "";
    if (torrent.downBps == 0 && install && install->waiting)
        return kBetween + "torrents/stream/waiting"_i18n;
    return kBetween + speedText(torrent.downBps) + kBetween + peersText(torrent.peers);
}

// A finished one sending to other peers: "Sharing · ↑ 1,2 MB/s · Shared 40 MB".
std::string sharingFacts(const TorrentStatus& torrent) {
    const seeding::Sharing sharing = seeding::sharingOf(torrent);
    if (!sharing.on)
        return "";
    return kBetween + "torrents/seeding/status"_i18n + kBetween +
           brls::getStr("torrents/seeding/stats", speedText((uint64_t)std::max<int64_t>(0, sharing.upBps)),
                        sizeText((uint64_t)std::max<int64_t>(0, sharing.sentBytes)));
}

// What a row says under its name: "Downloading · 61% · 5,2 MB/s · 4 peers",
// or, once it is being installed, "Installing · 43% · 12,1 MB/s", or both at
// once: "Downloading and installing · 42% · 5,2 MB/s · 4 peers".
std::string rowState(const TorrentStatus& torrent, const InstallStatus* install) {
    if (streaming(torrent)) {
        std::string line = streamStateText(torrent);
        if (!listless(torrent.state))
            line += kBetween + brls::getStr("downloads/percent", library::streamPercent(torrent, install));
        return line + streamFacts(torrent, install);
    }
    if (install) {
        std::string line = installStateText(*install);
        if (install->state == InstallState::Running || (installing(*install) && install->bytesDone > 0))
            line += kBetween + brls::getStr("downloads/percent", installPercent(*install));
        if (install->state == InstallState::Running && install->writeBps > 0)
            line += kBetween + speedText(install->writeBps);
        return line + sharingFacts(torrent);
    }
    std::string line = stateText(torrent.state);
    if (torrent.state == TorrentState::Done)
        return line + sharingFacts(torrent);
    if (listless(torrent.state) || torrent.bytesTotal == 0)
        return line;
    if (torrent.bytesDone > 0 || active(torrent.state))
        line += kBetween + percentText(torrent);
    if (torrent.state == TorrentState::Running)
        line += kBetween + speedText(torrent.downBps) + kBetween + peersText(torrent.peers);
    return line;
}

std::string refusalText(TorrentRefusal refusal, uint64_t pieceLength = 0) {
    return torrentRefusalText(refusal, pieceLength);
}

// "16 MiB": the unit the pieces of a torrent are chosen in.
std::string pieceText(uint64_t bytes) {
    return bytes % (1024 * 1024) == 0 ? fmt::format("{} MiB", bytes / (1024 * 1024))
                                      : fmt::format("{} KiB", bytes / 1024);
}

} // namespace

std::string torrentRefusalText(TorrentRefusal refusal, uint64_t pieceLength) {
    switch (refusal) {
    case TorrentRefusal::NoTracker:
        return "torrents/refused/no_tracker"_i18n;
    case TorrentRefusal::PiecesTooLarge:
        // A link that failed before the app kept the length has only the reason.
        return pieceLength == 0 ? "torrents/refused/pieces"_i18n
                                : brls::getStr("torrents/refused/pieces_size", pieceText(pieceLength),
                                               pieceText(TorrentService::kMaxPieceLength));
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
    case TorrentRefusal::BadMagnet:
        return "torrents/refused/bad_magnet"_i18n;
    case TorrentRefusal::NoPeerSource:
        return "torrents/refused/no_peer_source"_i18n;
    case TorrentRefusal::NoPeers:
        return "torrents/refused/no_peers"_i18n;
    case TorrentRefusal::NoMetadata:
        return "torrents/refused/no_metadata"_i18n;
    default:
        return "torrents/refused/not_torrent"_i18n;
    }
}

namespace {

void say(const std::string& message) {
    auto* dialog = new Dialog(message);
    dialog->addButton("hints/ok"_i18n, [] {});
    dialog->open();
}

void openAdd() {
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
        items.push_back({name.substr(0, name.size() - 8),
                         [path = folder + "/" + name] { DownloadSheet::openTorrent(path); }});
    OptionsSheet::open("torrents/add"_i18n, std::move(items));
}

void confirmCancel(const TorrentStatus& torrent) {
    auto* confirm = new Dialog(brls::getStr("torrents/cancel_message", torrent.name));
    confirm->addButton("torrents/keep"_i18n, [] {});
    confirm->addButton("downloads/action/cancel"_i18n,
                       [id = torrent.id] { TorrentService::instance().cancel(id); });
    confirm->open();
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
// the folders they leave empty go too. The torrent leaves first: while it
// shares, its files are open, and the Switch removes no open file.
void deleteDownloaded(const InstallStatus& install) {
    const fs::path top = fs::path(emu::fromUtf8(TorrentService::downloadsFolder())).lexically_normal();
    const std::vector<std::string> paths = downloadedOf(install.id);
    // Its seed has the files open: clear() returns once it closed them.
    InstallService::instance().remove(install.id);
    TorrentService::instance().clear(install.id);
    std::error_code ec;
    for (const std::string& path : paths) {
        fs::path at = fs::path(emu::fromUtf8(path)).lexically_normal();
        fs::remove_all(at, ec);
        for (at = at.parent_path(); at != top && at.has_relative_path() && fs::remove(at, ec);)
            at = at.parent_path();
    }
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

// On the place said with the download. Without one: asked when both have
// room, else on the one that has. A place that filled up meanwhile is not
// swapped for the other unasked.
void installDownloaded(const TorrentStatus& torrent, const std::vector<std::string>& paths) {
    InstallService& installer = InstallService::instance();
    library::Space space;
    const bool cardKnown = installer.freeSpace(InstallTarget::SdCard, space.card);
    space.hasInternal = installer.freeSpace(InstallTarget::Internal, space.internal);
    const library::Where said =
        torrent.install == TorrentInstall::Internal ? library::Where::Internal : library::Where::Card;
    const library::InstallPlan plan = library::installPlan(
        bytesOf(paths), cardKnown, space, torrent.install == TorrentInstall::Unset ? nullptr : &said);
    const InstallTarget target =
        plan.where == library::Where::Internal ? InstallTarget::Internal : InstallTarget::SdCard;
    switch (plan.step) {
    case library::InstallStep::Ask:
        chooseTarget(torrent, paths);
        break;
    case library::InstallStep::OfferOther: {
        const InstallTarget full = said == library::Where::Internal ? InstallTarget::Internal : InstallTarget::SdCard;
        auto* offer = new Dialog(brls::getStr("torrents/install/other", targetText(full), targetText(target)));
        offer->addButton("common/cancel"_i18n, [] {});
        offer->addButton(brls::getStr("torrents/install/other_confirm", targetText(target)),
                         [torrent, paths, target] {
                             TorrentService::instance().setInstall(torrent.id, target == InstallTarget::Internal
                                                                                   ? TorrentInstall::Internal
                                                                                   : TorrentInstall::SdCard);
                             startInstall(torrent, paths, target);
                         });
        offer->open();
        break;
    }
    case library::InstallStep::Install:
    case library::InstallStep::NoSpace:
        // Without room, startInstall says how much is missing there.
        startInstall(torrent, paths, target);
        break;
    }
}

} // namespace


// MARK: - TorrentRows

TorrentRows::TorrentRows(std::function<void()> changed) {
    token = TorrentService::instance().subscribe([changed](const TorrentEvent&) { changed(); });
    installToken = InstallService::instance().subscribe([changed](const InstallEvent&) { changed(); });
    read();
}

TorrentRows::~TorrentRows() {
    TorrentService::instance().unsubscribe(token);
    InstallService::instance().unsubscribe(installToken);
}

void TorrentRows::read() {
    shown = TorrentService::instance().snapshot();
    installs.clear();
    for (InstallStatus& install : InstallService::instance().snapshot())
        installs[install.id] = std::move(install);
}

const TorrentStatus* TorrentRows::find(const std::string& key) const {
    for (const TorrentStatus& torrent : shown)
        if (keyOf(torrent.id) == key)
            return &torrent;
    return nullptr;
}

const InstallStatus* TorrentRows::installOf(const std::string& id) const {
    const auto it = installs.find(id);
    return it == installs.end() ? nullptr : &it->second;
}

size_t TorrentRows::downloading() const {
    return std::count_if(shown.begin(), shown.end(), [](const TorrentStatus& t) { return active(t.state); });
}

size_t TorrentRows::paused() const {
    return std::count_if(shown.begin(), shown.end(),
                         [](const TorrentStatus& t) { return t.state == TorrentState::Paused; });
}

void TorrentRows::pauseAll() const { TorrentService::instance().pauseAll(); }
void TorrentRows::resumePaused() const { TorrentService::instance().resumePaused(); }

std::string TorrentRows::cancelHint(const TorrentStatus& torrent) const {
    const InstallStatus* install = installOf(torrent.id);
    // Installing as it downloads: the download goes, and what it installed of the package it was in.
    if (streaming(torrent))
        return "downloads/action/cancel"_i18n;
    return install && installing(*install)       ? "torrents/install/cancel"_i18n
           : torrent.state == TorrentState::Done ? "torrents/remove"_i18n
                                                 : "downloads/action/cancel"_i18n;
}

void TorrentRows::cancel(const TorrentStatus& torrent) const {
    const InstallStatus* install = installOf(torrent.id);
    if (streaming(torrent)) {
        confirmCancel(torrent);
    } else if (install && installing(*install)) {
        confirmCancelInstall(*install);
    } else if (torrent.state == TorrentState::Done) {
        // An interrupted installation is cleaned up as it goes.
        InstallService::instance().remove(torrent.id);
        TorrentService::instance().clear(torrent.id);
    } else {
        confirmCancel(torrent);
    }
}

// A list, so that what a finished download can become (installing it, for
// one) is one more row here.
void TorrentRows::openFinished(const TorrentStatus& torrent) const {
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
            items.push_back({"torrents/install/action"_i18n, [torrent, paths] { installDownloaded(torrent, paths); },
                             sizeText(bytesOf(paths))});
    }
    // Installed as it came, only the files that are not packages are on the card.
    if (install && install->state == InstallState::Done && !downloadedOf(id).empty()) {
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

void TorrentRows::addRows(std::vector<RoomItem>& rows, const std::function<void()>& refresh) const {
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
        else if (state == TorrentState::Choosing)
            hint = "torrents/choose"_i18n;
        const InstallStatus* install = installOf(id);
        // One that installs as it downloads fails with its download, which tries both again.
        const bool installFailed = install && install->state == InstallState::Failed && !torrent.stream;
        if (installFailed)
            hint = "torrents/retry"_i18n;
        rows.push_back({keyOf(id),
                        {library::cleanTitle(torrent.name), rowState(torrent, install)},
                        hint,
                        [this, torrent, installFailed, refresh] {
                            TorrentService& service = TorrentService::instance();
                            if (installFailed) {
                                InstallService::instance().retry(torrent.id);
                                return;
                            }
                            if (torrent.state == TorrentState::Done) {
                                openFinished(torrent);
                                return;
                            }
                            if (torrent.state == TorrentState::Choosing) {
                                DownloadSheet::openQueued(torrent.id);
                                return;
                            }
                            if (active(torrent.state))
                                service.pause(torrent.id);
                            else
                                service.resume(torrent.id);
                            refresh();
                        },
                        nullptr,
                        [this, id] { return infoOf(id); }});
    }
    const std::string folder = TorrentService::torrentsFolder();
    rows.push_back({"torrent-add", {"torrents/add"_i18n}, "", [] { openAdd(); }, nullptr, [folder] {
                        RoomInfo info;
                        info.text = brls::getStr("torrents/add_body", folder, TorrentService::downloadsFolder());
                        return info;
                    }});
}

RoomInfo TorrentRows::infoOf(const std::string& id) const {
    RoomInfo info;
    for (const TorrentStatus& torrent : shown) {
        if (torrent.id != id)
            continue;
        const auto line = [&info](const std::string& name, const std::string& value) {
            info.text += (info.text.empty() ? "" : "\n") + name + ": " + value;
        };
        if (streaming(torrent)) {
            const InstallStatus* install = installOf(id);
            const int percent = library::streamPercent(torrent, install);
            info.big = brls::getStr("downloads/percent", percent);
            info.progress = percent / 100.0f;
            info.facts = streamStateText(torrent) + streamFacts(torrent, install);
            if (torrent.state == TorrentState::Running || torrent.state == TorrentState::Verifying) {
                const TorrentSpeedHistory::Samples speeds = TorrentService::instance().speedHistory(id);
                info.graph.assign(speeds.begin(), speeds.end());
                info.graphPeak =
                    brls::getStr("torrents/peak", speedText(*std::max_element(speeds.begin(), speeds.end())));
            }
            if (torrent.state == TorrentState::Failed)
                line("torrents/tile/error"_i18n, install && install->state == InstallState::Failed
                                                     ? install->error
                                                     : torrent.why != TorrentRefusal::None
                                                           ? refusalText(torrent.why, torrent.pieceLength)
                                                           : torrent.error);
            if (torrent.state == TorrentState::Paused)
                line("torrents/tile/reason"_i18n, torrent.pause == TorrentPause::DiskFull
                                                      ? "torrents/reason/disk"_i18n
                                                      : "torrents/reason/user"_i18n);
            line("torrents/stream/downloaded"_i18n,
                 brls::getStr("torrents/of", sizeText(torrent.bytesDone), sizeText(torrent.bytesTotal)));
            if (install) {
                line("torrents/stream/installed"_i18n,
                     brls::getStr("torrents/of", sizeText(install->bytesDone), sizeText(install->bytesTotal)));
                line("torrents/install/tile/target"_i18n, targetText(install->target));
                if (install->paths.size() > 1)
                    line("torrents/install/tile/package"_i18n,
                         brls::getStr("torrents/of",
                                      std::min<size_t>(install->packagesDone + 1, install->paths.size()),
                                      install->paths.size()));
            }
            line("torrents/stream/card"_i18n, "torrents/stream/card_note"_i18n);
            return info;
        }
        if (const InstallStatus* install = installOf(id)) {
            // The installation, not the download: no network graph.
            info.big = brls::getStr("downloads/percent", installPercent(*install));
            info.progress = installPercent(*install) / 100.0f;
            info.facts = installStateText(*install);
            if (install->state == InstallState::Running && install->writeBps > 0)
                info.facts += kBetween + speedText(install->writeBps);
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
        info.facts = stateText(torrent.state);
        const std::string error =
            torrent.why != TorrentRefusal::None ? refusalText(torrent.why, torrent.pieceLength) : torrent.error;
        // A magnet link without its file list: no size, no pieces, no figure.
        if (listless(torrent.state) || torrent.bytesTotal == 0) {
            info.placeholder = library::cleanTitle(torrent.name);
            if (torrent.state == TorrentState::FetchingInfo)
                info.text = brls::getStr("torrents/fetching_body", TorrentService::kMetadataTimeoutMs / 1000);
            else if (torrent.state == TorrentState::Choosing)
                info.text = "torrents/choosing_body"_i18n;
            else if (torrent.state == TorrentState::Failed)
                line("torrents/tile/error"_i18n, error);
            else if (torrent.state == TorrentState::Paused)
                line("torrents/tile/reason"_i18n, "torrents/reason/user"_i18n);
            return info;
        }
        info.big = percentText(torrent);
        info.progress = percentOf(torrent) / 100.0f;
        if (torrent.state == TorrentState::Running || torrent.state == TorrentState::Verifying) {
            const TorrentSpeedHistory::Samples speeds = TorrentService::instance().speedHistory(id);
            info.graph.assign(speeds.begin(), speeds.end());
            info.graphPeak =
                brls::getStr("torrents/peak", speedText(*std::max_element(speeds.begin(), speeds.end())));
        }
        if (torrent.state == TorrentState::Running)
            info.facts += kBetween + speedText(torrent.downBps) + kBetween + peersText(torrent.peers);

        if (torrent.state == TorrentState::Paused)
            line("torrents/tile/reason"_i18n, torrent.pause == TorrentPause::DiskFull
                                                  ? "torrents/reason/disk"_i18n
                                                  : "torrents/reason/user"_i18n);
        if (torrent.state == TorrentState::Failed)
            line("torrents/tile/error"_i18n, error);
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

// MARK: - Magnet links

void watchMagnets() {
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    // Events repeat a state: each torrent is said once per time it waits.
    auto waiting = std::make_shared<std::set<std::string>>();
    // Never unsubscribed: it lives as long as the app.
    TorrentService::instance().subscribe([waiting](const TorrentEvent& event) {
        const TorrentStatus& torrent = event.status;
        // The sheet that asked for the list is open on it: the user is looking at the files.
        if (event.removed || torrent.state != TorrentState::Choosing || DownloadSheet::deciding(torrent.id)) {
            waiting->erase(torrent.id);
            return;
        }
        if (waiting->insert(torrent.id).second)
            Application::notify(brls::getStr("torrents/choose_notice", torrent.name));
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
        // Sent from the browser: web_manager deletes its files and says so.
        if (install.id.rfind("web-", 0) == 0)
            return;
        // Installed as it came: its packages were never on the card.
        if (install.streamed) {
            Application::notify(brls::getStr("torrents/stream/done", install.name));
            return;
        }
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
        // One that installs as it downloads goes on with its download.
        if (install.state == InstallState::Interrupted && !install.streamed)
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
