//
//  pc_saves_service.hpp
//  Equinox
//
//  Backs the console games' saves up on a paired Solstice PC, and brings
//  them back from there, on a thread of its own (utils/PcSaves.hpp does the
//  work). A backup runs when Equinox comes back from a game (that console's
//  folder), once a day when it opens, and when asked in the settings. Like
//  the other transfers it stops for a stream or a game (transfers::suspend);
//  a backup cut off that way runs again afterwards.
//
//  It also asks the paired PCs, once a minute, for the files they have to send
//  (utils/PcOutbox.hpp) and hands them to DownloadService (pc_outbox_runner).
//
//  Every call and every callback is on the UI thread.
//

#pragma once

#include "Host.hpp"
#include "PcSaves.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

class PcSavesService {
  public:
    static PcSavesService& instance();

    void start();
    // Before main() returns: stops what runs and joins the thread.
    void shutdown();

    // A backup of one console (when its game ends) or of every console (once
    // a day, or `manual` from the settings: then it runs even when the day
    // has not passed). Nothing happens when the backup is off.
    void backupConsole(const std::string& slug);
    void backupAll(bool manual);
    // At start: backupAll(false) when a day went by since the last one.
    void backupIfDue();

    // What the PC keeps of one console. `done(outcome, files)`.
    using ListDone = std::function<void(pcsaves::Outcome, std::vector<pcsaves::Entry>)>;
    void list(const std::string& kind, const std::string& console, ListDone done);
    using VersionsDone = std::function<void(pcsaves::Outcome, std::vector<pcsaves::Version>)>;
    void versions(const std::string& kind, const std::string& console, const std::string& path, VersionsDone done);
    // Brings files back; what is here goes to saves/.before-restore/<stamp>
    // first. `version` only with one path; empty: the PC's current files.
    struct Restore {
        std::string kind, console;
        std::vector<pcsaves::Entry> files;
        std::string version;
    };
    // `done(outcome, restored)`.
    void restore(Restore what, std::function<void(pcsaves::Outcome, int)> done);

    // Same contract as the other transfers: nested; `stopped` once nothing
    // transfers.
    void suspend(std::function<void()> stopped);
    void resumeAll();
    bool suspended() const { return suspended_ > 0; }

    // Asks the paired PCs that are on for what they send now. Once a minute by
    // itself while Home shows and nothing streams; a PC without an outbox, or
    // that did not answer, is left alone for a while (PcOutbox.hpp).
    void checkOutbox();
    // Home tells how to know it is the screen on top (a screen pushed over it
    // gets no event), and which paired PCs are on. UI thread.
    void setHomeShown(std::function<bool()> shown);
    void setOnlineHosts(std::vector<Host> hosts);
    // A link to the paired PC at the first of `addresses` that answers as one.
    // Null when none does, or once `cancel` is set. Any thread.
    static std::unique_ptr<pcsaves::Link> connect(const std::vector<std::string>& addresses,
                                                  const std::atomic<bool>* cancel);

    struct Status {
        bool running = false, paused = false;
        std::string host;  // the PC of the last backup
        int done = 0, total = 0;
        bool hasLast = false;  // a backup ended since the app opened
        pcsaves::Result last;
    };
    Status status() const;
    // Goes up with each change of status().
    unsigned changes() const { return changes_.load(); }

  private:
    struct Job {
        enum class Kind { Backup, Request, Outbox } kind = Kind::Backup;
        std::vector<std::string> consoles;  // Backup
        bool all = false;
        // Request: runs on the worker with the host's link, or null when no PC answered.
        std::function<void(pcsaves::Link*, pcsaves::Outcome, const std::atomic<bool>*)> run;
        std::vector<Host> hosts;
        std::string preferred;
        std::vector<std::string> kinds;
    };

    PcSavesService() = default;
    void enqueue(Job job);
    Job makeJob() const;
    void loop();
    void runBackup(Job& job);
    void runOutbox(const Job& job);
    void touch() { changes_++; }
    void stoppedIfIdle();
    void updateOutboxTimer();

    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> queue_;
    bool quit_ = false;
    bool busy_ = false;
    bool held_ = false;  // suspended: no job starts
    std::atomic<bool> cancel_{false};
    int suspended_ = 0;  // UI thread
    std::vector<std::function<void()>> stopped_;  // UI thread
    Status status_;
    std::atomic<unsigned> changes_{0};
    // Files from the PC the user cancelled in Downloads: the PC hears of it
    // at the next check instead of sending them again.
    std::set<std::string> cancelledFiles_;
    std::function<bool()> homeShown_;   // UI thread
    std::vector<Host> onlineHosts_;     // UI thread
    int64_t lastOutboxCheck_ = 0;       // UI thread
    // PCs not asked again before a time (pcoutbox::askAgainAt), by address.
    std::map<std::string, int64_t> outboxSkip_;  // mutex_
};
