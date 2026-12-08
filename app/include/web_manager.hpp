//
//  web_manager.hpp
//  Equinox
//
//  "Manage from the browser": a page on the home network to change the
//  settings, see and remove installed games, back up saves and install
//  packages by dropping them. Off by default; it serves while the setting is
//  on and the app is open, and pauses with the transfers (a stream or a game)
//  through transfers::suspend. The server is app/src/web. UI thread.
//

#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace webmgr {

// At start: cleans uploads left behind, and serves if the setting is on.
void init();
// The setting: saves it and starts or stops.
void turn(bool on);
// Before main() returns.
void shutdown();

// Same contract as the other transfers: nested; `stopped` once it no longer
// serves.
void suspend(std::function<void()> stopped);
void resumeAll();

struct Status {
    bool on = false, serving = false, paused = false;
    std::string lan, tailnet;  // the page's addresses; empty when unknown
    std::string pin;
    std::string error;         // why it does not serve
    int browsers = 0;          // open connections
    size_t sessions = 0;
    std::string last;          // the last action's key under settings/web/actions/
    int64_t lastAt = 0;        // when, seconds since the epoch
};
Status status();
// Goes up with each change of status().
unsigned changes();

void newPin();
void revokeSessions();

}  // namespace webmgr
