//
//  host_link.hpp
//  Equinox
//
//  A paired PC: whether it is on, its games, and what can be done with it.
//

#pragma once

#include "GameStreamClient.hpp"
#include "Settings.hpp"

#include <borealis.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

enum class HostState { FETCHING, ONLINE, RUNNING, ASLEEP, UNREACHABLE };

class HostLink : public std::enable_shared_from_this<HostLink> {
  public:
    static std::shared_ptr<HostLink> make(const Host& host);

    // Asks the PC again.
    void refresh();
    // State, running game or games changed.
    std::function<void()> onChanged;

    const Host& getHost() const { return host; }
    HostState getState() const { return state; }
    bool online() const { return state == HostState::ONLINE || state == HostState::RUNNING; }
    const AppInfo& getRunningApp() const { return runningApp; }
    // Last known; kept while the PC is asleep or away.
    const AppInfoList& getApps() const { return apps; }
    bool appsKnown() const { return known; }
    // They are from the last time: the PC has not sent its games yet.
    bool appsRemembered() const { return remembered; }
    // The games can be shown: the PC is on, or they are from the last time and
    // it has not answered yet.
    bool showsApps() const {
        return known && (online() || (state == HostState::FETCHING && remembered));
    }
    // False when the PC answers but no longer accepts this Switch.
    bool isPaired() const { return paired; }
    // Why the games could not be read, or empty.
    const std::string& getError() const { return error; }
    std::string statusText() const;
    std::string infoText() const;
    std::string address() const;
    // The file with the picture of the PC's user, or empty.
    std::string picture() const;

    // onlyThis: an error, not the running game, when the PC runs another one.
    static void play(const Host& host, const AppInfo& app, bool onlyThis = false);
    void play(const AppInfo& app) { play(host, app, true); }
    void resumeRunningApp();
    void quitRunningApp();
    void wake();
    void openCapacityTest();
    // Asks Solstice to add the PC's installed Steam games to its library.
    void importSteamGames();
    void rename();
    // Edits the local and the remote address, checking the new ones first.
    void editConnection();
    void remove();
    // The next link to this PC queries it instead of showing the last state.
    static void forgetSnapshot(const Host& host);

  private:
    explicit HostLink(const Host& host) : host(host) {}

    Host host;
    HostState state = HostState::FETCHING;
    AppInfo runningApp{"", 0};
    AppInfoList apps;
    bool known = false;
    bool remembered = false;
    std::string error;
    bool paired = true;
    bool supports4K = false;
    uint64_t refreshGeneration = 0;
    bool requestInFlight = false;
    uint64_t wakeRequestGeneration = 0;
    uint64_t canceledWakeRequestGeneration = 0;

    // The links are made again when PCs change. They remember what they last
    // saw for a short while, so that doesn't query every PC again.
    struct Snapshot {
        HostState state;
        AppInfo runningApp;
        AppInfoList apps;
        bool known;
        bool supports4K;
        int64_t takenAt;
    };
    static std::map<std::string, Snapshot>& snapshots();
    void saveSnapshot();
    bool restoreSnapshot();

    void applyState(HostState newState);
    void changed() {
        if (onChanged)
            onChanged();
    }
};
