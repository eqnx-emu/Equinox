//
//  SeedingPrefs.hpp
//  Equinox
//
//  What the seeding settings accept: the port torrents listen on and the
//  caps of the seed cache. Kept apart from Settings so the console's rows,
//  the browser's check and the tests agree on one list.
//

#pragma once

#include <cstdint>
#include <vector>

namespace seeding {

// The port other peers reach: the one most clients use.
constexpr int kDefaultPort = 51413;

// 0: a free port the system picks. Else one above the reserved ports.
inline bool validPort(int port) { return port == 0 || (port >= 1024 && port <= 65535); }

// A port read back from settings.json; anything else goes back to the default.
inline int cleanPort(int port) { return validPort(port) ? port : kDefaultPort; }

// The seed cache's caps in MiB, as the rows offer them. 0: Auto, what the
// memory left after the download allows.
inline const std::vector<int>& cacheChoicesMb() {
    static const std::vector<int> choices{0, 32, 64, 128, 256};
    return choices;
}

// Where `mb` is among the choices; one not among them is Auto.
inline int cacheIndex(int mb) {
    const std::vector<int>& all = cacheChoicesMb();
    for (size_t i = 0; i < all.size(); i++)
        if (all[i] == mb)
            return (int)i;
    return 0;
}

inline int cleanCacheMb(int mb) { return cacheChoicesMb()[cacheIndex(mb)]; }

// What the engine takes: 0 for Auto, else bytes.
inline uint64_t cacheBytes(int mb) { return (uint64_t)cleanCacheMb(mb) * 1024 * 1024; }

}  // namespace seeding
