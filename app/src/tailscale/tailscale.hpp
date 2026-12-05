//
//  tailscale.hpp
//  Equinox
//
//  Joins a tailnet from inside Equinox (prototype, -DEQX_TAILSCALE=ON). The
//  tailscale-nx engine runs on a thread of its own, and the app's sockets go
//  through its socket layer (sockets.cpp), so a PC is reached at its 100.x
//  address or tailnet name from anywhere. It starts only while "Play away
//  from home" is on in the settings, and not when the tailscale-nx sysmodule
//  runs (that one already carries the app's sockets); otherwise there is no
//  thread, no memory and no connection.
//

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace tsnx {
class Backend;
class VSock;
} // namespace tsnx

namespace tailscale {

// From the UI thread. Starting and stopping run on a thread of their own,
// one at a time; a request while one runs is ignored (status() says it).
void turn(bool on);
// Stops, deletes the node keys from the SD card and starts again, with a new
// login link. The tailnet still lists the console: it is removed there.
void signOut();
// Before main() returns: waits for the above, then stops. No thread may
// outlive it.
void stop();

struct Status {
    bool sysmodule = false, running = false, authorized = false, starting = false, stopping = false;
    std::string loginUrl, address, peer;
    // The last path to a peer (peer): 1 direct, 0 or 2 relayed, -1 none yet.
    int path = -1;
};
Status status();
// Goes up on each change of status().
unsigned changes();

// For sockets.cpp: the socket layer while the engine runs, else null, and
// how many wrapped calls are inside it (counted before taking it).
extern std::atomic<tsnx::VSock*> layer;
extern std::atomic<int> inFlight;
tsnx::Backend& realSockets();
// The tailnet address (host order) of a MagicDNS name the engine knows.
bool resolve(const char* name, uint32_t* ip);

} // namespace tailscale
