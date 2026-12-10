#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace emu {

// PcFile: a game or package a paired Solstice PC sends (pc_outbox_runner.hpp).
// LibraryFile: a package read from an index address the user added (library_files_runner.hpp).
enum class DlKind { Cover, GameData, Runner, AppUpdate, Media, Port, PcFile, LibraryFile };
// Highest priority first: a lower enumerator runs before a higher one.
enum class DlPriority { Interactive, Visible, Batch, Background, Large };
enum class DlState { Queued, Running, Paused, Failed, Done };
// Waiting: did what it could; the rest needs a host that was closed to this run.
// Later: like Transient (the host's backoff), but the host was away or busy,
// not wrong: it does not count toward the task's failures.
enum class DlResult { Done, Gone, Transient, BadLogin, Quota, Disk, Invalid, Cancelled, Waiting, Later };

inline constexpr const char* kHostScreenScraper = "screenscraper";
inline constexpr const char* kHostLibretro = "libretro";
inline constexpr const char* kHostGitHub = "github";
inline constexpr const char* kHostSteamGridDb = "steamgriddb";
inline constexpr const char* kHostHbAppStore = "hbappstore";

// Whether a failed transfer is worth trying again: no HTTP error (no answer, a
// body cut short), a 5xx or a 429. Any other 4xx is the server's clear "no".
bool retryable(long httpStatus);

struct DlTask {
    std::string id;  // "gamedata:snes:Foo.sfc"
    DlKind kind = DlKind::Cover;
    DlPriority priority = DlPriority::Batch;
    std::string group;  // "snes", groups tasks on screen
    // The first one has to be free to run; the others only complete the task.
    std::vector<std::string> hosts;
    bool needsAll = false;            // only the other hosts' part is left
    std::vector<std::string> closed;  // hosts this run must leave alone
    bool resumable = false;
    std::string params;  // JSON owned by the task kind
    DlState state = DlState::Queued;
    int failures = 0;
    bool skipWait = false;  // an Interactive task may ignore a host backoff once
    // Paused by a full card, not by the user: a fresh request may resume it.
    bool diskPaused = false;
};

struct DlHostBlocks {
    bool badLogin = false;
    int64_t quotaUntil = 0;
};

// The tasks of one group and kind, counted by state, as the downloads screen
// shows them: one row per console and kind, not one per cover.
struct DlGroup {
    std::string group;
    DlKind kind = DlKind::Cover;
    size_t running = 0;
    size_t queued = 0;  // will run without the user
    size_t held = 0;    // Queued, but a host refused the login or is out of quota
    size_t paused = 0;
    size_t failed = 0;
    size_t finished = 0;  // done since the group last emptied
    std::string runningId;
    // What the running task fetches, as a person knows it: a cover's game
    // title, a game data's file name. Empty for the other kinds.
    std::string runningName;

    size_t remaining() const { return running + queued + held + paused + failed; }
    size_t total() const { return remaining() + finished; }
};

struct DlOverview {
    std::vector<DlGroup> groups;  // in the order their first task arrived
    // ScreenScraper blocks that hold a task back.
    bool badLogin = false;
    int64_t quotaUntil = 0;
    // A task is Paused because the card was full.
    bool diskFull = false;

    // Running and runnable Queued tasks: what runs without the user.
    size_t active() const;
    // How far the groups with active tasks are, from 0 to 1: what finished
    // over their total, the running task counted at `runningProgress`.
    float progress(float runningProgress) const;
};

// The name in a task id "<kind>:<group>:<name>", for covers and game data;
// empty otherwise.
std::string taskName(const DlTask& task);

// Scheduling state only: no threads, no I/O. The caller passes the clock in.
class DownloadQueue {
  public:
    // False when the id already exists and only the priority was raised (and,
    // for an Interactive request, its skipWait set).
    bool submit(DlTask task);
    // Many at once without the cost of submit per task. An id already known takes
    // the params and priority given here, unless it is Running; a Failed one goes
    // back to Queued, and so does one a full card paused; one the user paused
    // stays. Returns how many tasks became runnable.
    size_t submitAll(std::vector<DlTask> tasks);
    void setPriority(const std::string& id, DlPriority priority);
    // Marks the chosen task Running; nullptr if nothing can run or one is Running.
    DlTask* next(int64_t now);
    // True when the Running task is resumable and a higher priority task could run.
    bool shouldPreempt(int64_t now) const;
    // For Disk, returns the other tasks the full card paused; otherwise empty.
    std::vector<std::string> finish(const std::string& id, DlResult result,
                                    const std::string& host, int64_t now);
    void requeueRunning();  // suspend or preemption: back to Queued, no failure counted
    void pause(const std::string& id);
    // SD card full: pauses every Queued or Running task, marked as paused by
    // the card. Returns the ids it changed.
    std::vector<std::string> pauseAll();
    void resume(const std::string& id);
    void cancel(const std::string& id);
    void cancelGroup(const std::string& group, DlKind kind);
    // The user stopped a console's covers: they are dropped, and submit and
    // submitAll refuse that console's covers until releaseCovers. Saved with
    // the queue, so a restart does not bring them back either.
    void holdCovers(const std::string& group);
    void releaseCovers(const std::string& group);
    bool coversHeld(const std::string& group) const { return coverHolds_.count(group) > 0; }
    const std::set<std::string>& coverHolds() const { return coverHolds_; }
    // One pass each, for a whole group at once. Return the ids they changed.
    // A console's covers stay paused, and so do the ones asked for later, until
    // resumed. Saved with the queue.
    std::vector<std::string> pauseGroup(const std::string& group, DlKind kind);
    std::vector<std::string> resumeGroup(const std::string& group, DlKind kind);
    std::vector<std::string> retryGroup(const std::string& group, DlKind kind);  // Failed only
    std::vector<std::string> resumePaused();  // every Paused task, as after a full card
    void retryFailed();  // requeues Failed tasks, clears blocks and backoff
    // The user's "try now" for one host: clears its blocks and backoff and
    // requeues its Failed tasks. Returns the ids it held or failed.
    std::vector<std::string> retryHost(const std::string& host, int64_t now);
    // One Failed task back to Queued. False when it is not Failed.
    bool retry(const std::string& id);
    void clearLoginBlock();
    const std::set<std::string>& coverPauses() const { return coverPauses_; }
    // A host it needs refused the login or is out of quota.
    bool held(const DlTask& task, int64_t now) const;
    const std::vector<DlTask>& tasks() const { return tasks_; }
    DlHostBlocks blocks(const std::string& host) const;
    void setBlocks(const std::string& host, DlHostBlocks blocks);
    std::vector<std::pair<std::string, DlHostBlocks>> allBlocks() const;
    DlOverview overview(int64_t now) const;

  private:
    using GroupKey = std::pair<std::string, DlKind>;

    struct Backoff {
        int failures = 0;
        int64_t until = 0;
    };

    enum class HostState { Open, Waiting, Blocked };

    HostState hostState(const std::string& host, int64_t now) const;
    DlState startState(const DlTask& task) const;
    DlTask* find(const std::string& id);
    bool runnable(const DlTask& task, int64_t now, bool& usesSkipWait) const;
    bool hasRunning() const;
    // Forgets the group's finished count once it has no task left.
    void dropEmptyGroup(const GroupKey& key);

    std::vector<DlTask> tasks_;  // arrival order
    std::map<std::string, Backoff> backoff_;
    std::map<std::string, DlHostBlocks> blocks_;
    std::map<GroupKey, size_t> finished_;
    std::set<std::string> coverHolds_;  // consoles whose covers the user stopped
    std::set<std::string> coverPauses_;
};

}  // namespace emu
