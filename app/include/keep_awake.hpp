//
//  keep_awake.hpp
//  Equinox
//
//  Keeps the console from sleeping on its own while a game downloads or
//  installs (see utils/KeepAwake.hpp). UI thread.
//

#pragma once

namespace keepawake {

// Once a frame: looks at the transfers once a second.
void frame();
// At the exit: puts back what the console had. Also done when the process
// exits another way.
void shutdown();

}  // namespace keepawake
