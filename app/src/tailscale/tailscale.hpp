//
//  tailscale.hpp
//  Equinox
//
//  Joins a tailnet from inside Equinox (prototype, -DEQX_TAILSCALE=ON). The
//  tailscale-nx engine runs on a thread of its own, and the app's sockets go
//  through its socket layer (sockets.cpp), so a PC is reached at its 100.x
//  address or tailnet name from anywhere. It starts only when
//  sdmc:/equinox/tailscale/tailscale.ini exists; without it there is no
//  thread, no memory and no connection.
//

#pragma once

#include <atomic>
#include <cstdint>

namespace tsnx {
class Backend;
class VSock;
} // namespace tsnx

namespace tailscale {

void start();
// Before main() returns: no thread may outlive it.
void stop();

// For sockets.cpp: the socket layer while the engine runs, else null.
extern std::atomic<tsnx::VSock*> layer;
tsnx::Backend& realSockets();
// The tailnet address (host order) of a MagicDNS name the engine knows.
bool resolve(const char* name, uint32_t* ip);

} // namespace tailscale
