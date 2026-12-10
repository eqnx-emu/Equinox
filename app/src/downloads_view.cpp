//
//  downloads_view.cpp
//  Equinox
//

#include "downloads_view.hpp"

#if defined(EQX_EMU_UI)

#include "download_service.hpp"
#include "emu/Console.hpp"
#include "lock_screen.hpp"
#include "emu/RunnerInstaller.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <map>

using namespace brls;
using namespace brls::literals;

namespace {

// Thousands of cover events arrive during a batch: the screen reads the
// queue again at most four times a second.
constexpr auto kRefreshEvery = std::chrono::milliseconds(250);

const char* kindKey(emu::DlKind kind) {
    switch (kind) {
    case emu::DlKind::Cover:
        return "cover";
    case emu::DlKind::GameData:
        return "game_data";
    case emu::DlKind::Runner:
        return "runner";
    case emu::DlKind::AppUpdate:
        return "app_update";
    case emu::DlKind::Media:
        return "media";
    case emu::DlKind::Port:
        return "port";
    case emu::DlKind::PcFile:
        return "pc_file";
    case emu::DlKind::LibraryFile:
        return "library_file";
    }
    return "media";
}

// One task at a time: progress is its percent, not a count. A file from the
// PC can be gigabytes: its own percent says more than a count of files.
bool singleTask(emu::DlKind kind) {
    return kind == emu::DlKind::Runner || kind == emu::DlKind::AppUpdate || kind == emu::DlKind::Port ||
           kind == emu::DlKind::PcFile || kind == emu::DlKind::LibraryFile;
}

std::string groupKey(const emu::DlGroup& group) {
    return std::string(kindKey(group.kind)) + ":" + group.group;
}

std::string kindName(const emu::DlGroup& group) {
    return brls::getStr(std::string("downloads/kind/") + kindKey(group.kind));
}

// The heading the group is listed under: its console, or the app.
std::string sectionName(const emu::DlGroup& group) {
    if (group.kind == emu::DlKind::AppUpdate)
        return "title"_i18n;
    if (const ports::Port* port = ports::find(group.group))
        return port->title;
    const emu::Console* console = emu::findConsole(group.group);
    // A package from the PC or a source is the console's own, not an emulated one's.
    if (!console && (group.kind == emu::DlKind::PcFile || group.kind == emu::DlKind::LibraryFile))
        return "downloads/switch"_i18n;
    return console ? console->name : group.group;
}

std::string groupTitle(const emu::DlGroup& group) {
    if (group.kind == emu::DlKind::AppUpdate)
        return kindName(group);
    if (group.kind == emu::DlKind::Port)
        return sectionName(group);
    return brls::getStr("downloads/row", sectionName(group), kindName(group));
}

// "covers", or "cover" for one.
std::string unit(size_t count, emu::DlKind kind) {
    std::string key = std::string("downloads/unit/") + kindKey(kind);
    if (count == 1)
        key += "_one";
    return brls::getStr(key);
}

// "12 covers", or "1 cover".
std::string amount(size_t count, emu::DlKind kind) {
    return brls::getStr("downloads/amount", count, unit(count, kind));
}

enum class Phase { Running, Queued, Held, Paused, Failed };

Phase phaseOf(const emu::DlGroup& group) {
    if (group.running > 0)
        return Phase::Running;
    if (group.queued > 0)
        return Phase::Queued;
    if (group.held > 0)
        return Phase::Held;
    if (group.paused > 0)
        return Phase::Paused;
    return Phase::Failed;
}

int percentOf(const emu::DlGroup& group, float running) {
    float fraction = running;
    if (!singleTask(group.kind))
        fraction = (group.finished + (group.running > 0 ? running : 0.0f)) /
                   (float)std::max<size_t>(group.total(), 1);
    return std::clamp((int)std::floor(fraction * 100), 0, 100);
}

std::string percentText(int percent) { return brls::getStr("downloads/percent", percent); }

// What a row says on its right: "61%", "queued", "quota"...
std::string shortState(const emu::DlGroup& group, const emu::DlOverview& overview,
                       float running) {
    switch (phaseOf(group)) {
    case Phase::Running:
        return percentText(percentOf(group, running));
    case Phase::Queued:
        return "downloads/short/queued"_i18n;
    case Phase::Held:
        return overview.badLogin ? "downloads/short/login"_i18n : "downloads/short/quota"_i18n;
    case Phase::Paused:
        return "downloads/short/paused"_i18n;
    case Phase::Failed:
        return "downloads/short/failed"_i18n;
    }
    return "";
}

std::string stateText(const emu::DlGroup& group) {
    switch (phaseOf(group)) {
    case Phase::Running:
        return "downloads/state/running"_i18n;
    case Phase::Queued:
        return "downloads/state/queued"_i18n;
    case Phase::Held:
        return "downloads/state/held"_i18n;
    case Phase::Paused:
        return "downloads/state/paused"_i18n;
    case Phase::Failed:
        return "downloads/state/failed"_i18n;
    }
    return "";
}

bool pausable(const emu::DlGroup& group) {
    return group.running + group.queued + group.held > 0;
}

// "today at 14:05" or "tomorrow at 14:05": a quota lasts at most a day.
std::string quotaEnd(int64_t until) {
    const std::time_t end = static_cast<std::time_t>(until);
    const std::time_t now = std::time(nullptr);
    const std::tm* endLocal = std::localtime(&end);
    if (!endLocal)
        return "";
    const std::tm endTm = *endLocal;
    const std::tm* nowLocal = std::localtime(&now);
    if (!nowLocal)
        return "";
    const std::tm nowTm = *nowLocal;
    char clock[8];
    std::strftime(clock, sizeof(clock), "%H:%M", &endTm);
    const bool today = endTm.tm_yday == nowTm.tm_yday && endTm.tm_year == nowTm.tm_year;
    return brls::getStr(today ? "downloads/quota_today" : "downloads/quota_tomorrow",
                        std::string(clock));
}

void cancelGroup(const emu::DlGroup& group) {
    DownloadService& service = DownloadService::instance();
    // Covers are asked for again whenever a shelf fills: a cancel holds them.
    if (group.kind == emu::DlKind::Cover) {
        service.holdCovers(group.group);
        return;
    }
    service.cancelGroup(group.group, group.kind);
    if (group.kind == emu::DlKind::Port && !service.active(emu::portId(group.group)))
        ports::discard(group.group);
    // A runner keeps its .part across pauses. While the worker still runs
    // it, the runner removes it itself; the app update does the same in its
    // own listener.
    if (group.kind != emu::DlKind::Runner)
        return;
    const emu::Console* console = emu::findConsole(group.group);
    if (console && !service.active(emu::runnerId(group.group)))
        emu::discardRunnerDownload(*console);
}

// The groups of one console together, consoles in the order they arrived.
void sortBySection(std::vector<emu::DlGroup>& groups) {
    std::map<std::pair<bool, std::string>, size_t> first;
    for (const emu::DlGroup& group : groups)
        first.emplace(std::make_pair(group.kind == emu::DlKind::AppUpdate, group.group),
                      first.size());
    std::stable_sort(groups.begin(), groups.end(),
                     [&first](const emu::DlGroup& a, const emu::DlGroup& b) {
                         return first[{a.kind == emu::DlKind::AppUpdate, a.group}] <
                                first[{b.kind == emu::DlKind::AppUpdate, b.group}];
                     });
}

} // namespace

// "2 downloading  ·  1 paused", without the parts at zero.
std::string downloadsSummary(const emu::DlOverview& overview, size_t torrentsDownloading, size_t torrentsPaused) {
    size_t downloading = torrentsDownloading, paused = torrentsPaused;
    for (const emu::DlGroup& group : overview.groups) {
        if (group.running + group.queued > 0)
            downloading++;
        else if (phaseOf(group) == Phase::Paused)
            paused++;
    }
    std::string line;
    if (downloading > 0)
        line = brls::getStr("downloads/summary_running", downloading);
    if (paused > 0) {
        if (!line.empty())
            line += "  ·  ";
        line += brls::getStr(paused == 1 ? "downloads/summary_paused_one"
                                         : "downloads/summary_paused",
                             paused);
    }
    return line;
}

// MARK: - DownloadsRefresh

DownloadsRefresh::DownloadsRefresh(std::function<void()> refresh)
    : refresh_(std::move(refresh)) {
    token_ = DownloadService::instance().subscribe([this](const DlEvent& event) {
        stale_ = true;
        if (event.state == emu::DlState::Running) {
            runningId_ = event.id;
            progress_ = event.progress;
        }
    });
}

DownloadsRefresh::~DownloadsRefresh() { DownloadService::instance().unsubscribe(token_); }

void DownloadsRefresh::tick() {
    if (!stale_)
        return;
    const Clock::time_point at = Clock::now();
    if (at - last_ < kRefreshEvery)
        return;
    now();
}

void DownloadsRefresh::now() {
    stale_ = false;
    last_ = Clock::now();
    if (refresh_)
        refresh_();
}

float DownloadsRefresh::progressOf(const emu::DlGroup& group) const {
    return group.running > 0 && group.runningId == runningId_ ? progress_ : 0.0f;
}

// MARK: - DownloadsView

DownloadsView::DownloadsView() : refresher([this] { fill(); }), torrents([this] { refresher.touch(); }) {
    registerAction("downloads/action/cancel"_i18n, BUTTON_X, [this](View*) {
        if (const TorrentStatus* torrent = selectedTorrent()) {
            torrents.cancel(*torrent);
            return true;
        }
        const emu::DlGroup* group = selectedGroup();
        if (!group)
            return true;
        const emu::DlGroup target = *group;
        auto* confirm = new Dialog(target.kind == emu::DlKind::AppUpdate
                                       ? "downloads/cancel_update_message"_i18n
                                       : brls::getStr("downloads/cancel_message", groupTitle(target)));
        confirm->addButton("downloads/keep"_i18n, [] {});
        confirm->addButton("downloads/action/cancel"_i18n, [target] { cancelGroup(target); });
        confirm->open();
        return true;
    });
    registerAction("downloads/pause_all"_i18n, BUTTON_Y, [this](View*) {
        DownloadService& service = DownloadService::instance();
        if (resumesAll()) {
            service.resumePaused();
            torrents.resumePaused();
        } else {
            for (const emu::DlGroup& group : shown.groups)
                if (pausable(group))
                    service.pauseGroup(group.group, group.kind);
            torrents.pauseAll();
        }
        refresher.now();
        return true;
    });
    // Some downloads of a running group failed.
    registerAction("downloads/action/retry_one"_i18n, BUTTON_RT, [this](View*) {
        if (const emu::DlGroup* group = selectedGroup()) {
            const emu::DlGroup target = *group;
            DownloadService::instance().retryGroup(target.group, target.kind);
            refresher.now();
        }
        return true;
    });
    // While something downloads or installs: the black screen, + held to
    // come back.
    registerAction("lock/action"_i18n, BUTTON_START, [](View*) {
        lockscreen::lock();
        return true;
    });
    onMove = [this] { applyActions(); };
    refresher.now();
}

void DownloadsView::reveal(const std::string& key) {
    refresher.now();
    select(key);
}

void DownloadsView::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                         FrameContext* ctx) {
    refresher.tick();
    // Locking by itself needs this room open and in front.
    if (Activity* own = getParentActivity()) {
        const std::vector<Activity*> stack = Application::getActivitiesStack();
        if (!stack.empty() && stack.back() == own)
            lockscreen::roomShown();
    }
    RoomMenu::draw(vg, x, y, width, height, style, ctx);
}

const emu::DlGroup* DownloadsView::selectedGroup() const {
    for (const emu::DlGroup& group : shown.groups)
        if (groupKey(group) == selected())
            return &group;
    return nullptr;
}

bool DownloadsView::resumesAll() const {
    return shown.active() == 0 && torrents.downloading() == 0 &&
           (torrents.paused() > 0 || std::any_of(shown.groups.begin(), shown.groups.end(),
                                                 [](const emu::DlGroup& g) { return g.paused > 0; }));
}

void DownloadsView::applyActions() {
    const emu::DlGroup* group = selectedGroup();
    const TorrentStatus* torrent = selectedTorrent();
    const bool anyPausable =
        torrents.downloading() > 0 || std::any_of(shown.groups.begin(), shown.groups.end(), pausable);
    updateActionHint(BUTTON_Y, resumesAll() ? "downloads/resume_all"_i18n : "downloads/pause_all"_i18n);
    setActionAvailable(BUTTON_Y, resumesAll() || anyPausable);
    updateActionHint(BUTTON_X, torrent ? torrents.cancelHint(*torrent) : "downloads/action/cancel"_i18n);
    setActionAvailable(BUTTON_X, group != nullptr || torrent != nullptr);
    if (group && group->failed > 1)
        updateActionHint(BUTTON_RT, brls::getStr("downloads/action/retry_failed", group->failed));
    else
        updateActionHint(BUTTON_RT, "downloads/action/retry_one"_i18n);
    setActionAvailable(BUTTON_RT, group && group->failed > 0 && phaseOf(*group) != Phase::Failed);
    setActionAvailable(BUTTON_START, lockscreen::busy());
}

void DownloadsView::fill() {
    shown = DownloadService::instance().overview();
    sortBySection(shown.groups);
    torrents.read();
    top = downloadsSummary(shown, torrents.downloading(), torrents.paused());

    std::vector<RoomItem> rows;
    const auto notice = [&rows](const std::string& key, const std::string& text, const std::string& action,
                                std::function<void()> run) {
        rows.push_back({key, {action}, "", std::move(run), nullptr, [text] {
                            RoomInfo info;
                            info.text = text;
                            return info;
                        }});
    };
    // The user's "try now": lifts the ScreenScraper block for one more go.
    const auto tryNow = [this] {
        DownloadService::instance().retryHost(emu::kHostScreenScraper);
        refresher.now();
    };
    if (shown.badLogin)
        notice("login", "downloads/login_notice"_i18n, "downloads/try_now"_i18n, tryNow);
    if (shown.quotaUntil > 0)
        notice("quota", brls::getStr("downloads/quota_notice", quotaEnd(shown.quotaUntil)),
               "downloads/try_now"_i18n, tryNow);
    // After a full card everything is paused: this is how it goes on.
    if (shown.diskFull)
        notice("disk", "downloads/disk_notice"_i18n, "downloads/resume_all"_i18n, [this] {
            DownloadService::instance().resumePaused();
            refresher.now();
        });

    for (const emu::DlGroup& group : shown.groups) {
        const std::string key = groupKey(group);
        // Part of a running group may be paused: it resumes first.
        const bool pause = pausable(group) && group.paused == 0, retry = !pausable(group) && group.paused == 0;
        rows.push_back({key,
                        {groupTitle(group), shortState(group, shown, refresher.progressOf(group))},
                        pause   ? "downloads/action/pause"_i18n
                        : retry ? "downloads/action/retry_one"_i18n
                                : "downloads/action/resume"_i18n,
                        [this, group, pause, retry] {
                            DownloadService& service = DownloadService::instance();
                            if (pause)
                                service.pauseGroup(group.group, group.kind);
                            else if (retry)
                                service.retryGroup(group.group, group.kind);
                            else
                                service.resumeGroup(group.group, group.kind);
                            refresher.now();
                        },
                        nullptr, [this, key] { return infoOf(key); }});
    }
    if (rows.empty() && torrents.empty())
        rows.push_back({"none", {"downloads/empty_title"_i18n, "", "", true}, "", nullptr, nullptr, [] {
                            RoomInfo info;
                            info.text = "downloads/empty_body"_i18n;
                            return info;
                        }});
    torrents.addRows(rows, [this] { refresher.now(); });
    setItems(std::move(rows));
    applyActions();
}

RoomInfo DownloadsView::infoOf(const std::string& key) const {
    RoomInfo info;
    for (const emu::DlGroup& group : shown.groups) {
        if (groupKey(group) != key)
            continue;
        const int percent = percentOf(group, refresher.progressOf(group));
        info.facts = stateText(group);
        if (singleTask(group.kind) && group.running == 0) {
            info.placeholder = sectionName(group);
            continue;
        }
        info.big = brls::getStr("downloads/percent", percent);
        info.progress = percent / 100.0f;
        if (singleTask(group.kind))
            continue;
        info.facts = brls::getStr("downloads/progress", group.finished, group.total(),
                                  unit(group.total(), group.kind));
        const auto line = [&info](const std::string& name, const std::string& value) {
            info.text += (info.text.empty() ? "" : "\n") + name + ": " + value;
        };
        if (!group.runningName.empty())
            line("downloads/tile/now"_i18n, group.runningName);
        line("downloads/tile/left"_i18n, amount(group.remaining() - group.failed, group.kind));
        if (group.failed > 0)
            line("downloads/tile/failed"_i18n, amount(group.failed, group.kind));
    }
    return info;
}

// MARK: - Full card

void watchDiskStops() {
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    // One stop sends an event per paused task: said once, until a task runs
    // again after the user freed space and resumed.
    auto said = std::make_shared<bool>(false);
    // Never unsubscribed: it lives as long as the app.
    DownloadService::instance().subscribe([said](const DlEvent& event) {
        if (event.state == emu::DlState::Running) {
            *said = false;
            return;
        }
        if (event.result != emu::DlResult::Disk || *said)
            return;
        *said = true;
        Application::notify("downloads/disk_paused"_i18n);
    });
}

#endif // EQX_EMU_UI
