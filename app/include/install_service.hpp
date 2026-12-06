//
//  install_service.hpp
//  Equinox
//
//  Installs the .nsp and .nsz packages of a finished download on the console,
//  one at a time, on its own thread. The installer is the one in
//  app/src/install. What it was installing is saved: after a restart those
//  come back as Interrupted, to be resumed or cleaned up. All methods are
//  thread-safe; listeners and `stopped` callbacks run on the UI thread.
//

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Interrupted: the app closed, or the console went off, in the middle.
enum class InstallState { Queued, Running, Done, Failed, Interrupted };
enum class InstallTarget { SdCard, Internal };

struct InstallStatus {
    std::string id;    // the caller's: the torrent's
    std::string name;
    InstallState state = InstallState::Queued;
    InstallTarget target = InstallTarget::SdCard;
    std::vector<std::string> paths;  // the packages, in the order they install
    uint32_t packagesDone = 0;
    uint64_t bytesDone = 0, bytesTotal = 0;  // package bytes read
    uint64_t writeBps = 0;                   // onto the console
    bool alreadyInstalled = false;           // Done, and nothing was new
    std::string error;                       // Failed
};

struct InstallEvent {
    InstallStatus status;
    bool removed = false;
};

class InstallService {
  public:
    // The internal memory keeps this much free, whatever is installed.
    static constexpr uint64_t kInternalMargin = 512ull * 1024 * 1024;

    static InstallService& instance();

    void start(const std::string& stateDir = stateFolder());
    // Stops at a safe point; what was installing is Interrupted next time.
    void shutdown();

    // Same contract as TorrentService: nested, `stopped` once nothing is
    // being written to the console.
    void suspend(std::function<void()> stopped);
    void resumeAll();
    bool suspended() const;

    // A package this installs, by its name.
    static bool installable(const std::string& path);
    // Base games first, then updates, then add-on content, told by the title
    // ID in the file name; a name without one keeps its place.
    static void order(std::vector<std::string>& paths);
    // 0 when it is not there. Reads through a folder of parts.
    static uint64_t sizeOf(const std::string& path);
    // False when the console does not say.
    bool freeSpace(InstallTarget target, uint64_t& bytes) const;

    // False when `id` is already here and not over, or `paths` is empty.
    bool submit(const std::string& id, const std::string& name, std::vector<std::string> paths,
                InstallTarget target);
    // Failed or Interrupted: again, from where the journal says.
    void retry(const std::string& id);
    // Queued or Running: undoes what it wrote. Interrupted: cleans what the
    // last session left. Any state: the entry goes.
    void remove(const std::string& id);

    std::vector<InstallStatus> snapshot() const;
    bool find(const std::string& id, InstallStatus& out) const;

    int subscribe(std::function<void(const InstallEvent&)> listener);
    void unsubscribe(int token);

    static std::string stateFolder();

    // Test hook: milliseconds slept after each block, to stay in the middle.
    void debugBlockDelay(int ms);
    // The longest a suspend took to stop the worker, in milliseconds.
    uint64_t debugLongestStopMs() const;

  private:
    struct Entry {
        InstallStatus status;
        bool cancel = false;  // remove() while it may be installing
    };
    enum class Outcome { Done, Failed, Stopped, Cancelled };

    void worker();
    Outcome install(const std::shared_ptr<Entry>& entry, std::string& error, bool& anyNew);
    Outcome installPackage(const std::shared_ptr<Entry>& entry, uint32_t index, uint64_t before,
                           std::string& error, bool& alreadyInstalled);
    void discard(const InstallStatus& status);
    void load();
    void save(std::unique_lock<std::mutex>& lock);
    void post(InstallEvent event);
    std::shared_ptr<Entry> entry(const std::string& id) const;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    std::string stateDir_;
    std::vector<std::shared_ptr<Entry>> entries_;
    std::vector<InstallStatus> discards_;  // removed while Interrupted: to clean
    std::vector<std::function<void()>> stoppedWaiters_;
    std::map<int, std::function<void(const InstallEvent&)>> listeners_;
    int nextToken_ = 1;
    int suspended_ = 0;
    bool started_ = false;
    bool quitting_ = false;
    bool busy_ = false;  // the worker is writing to the console
    bool dirty_ = false;
    int blockDelayMs_ = 0;
    uint64_t longestStopMs_ = 0;
    std::chrono::steady_clock::time_point stopAsked_{};
};
