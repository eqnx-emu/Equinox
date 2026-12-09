//
//  lock_screen.hpp
//  Equinox
//
//  The lock mode of a long download: a black screen that says how far it is,
//  touch and buttons ignored, the console's backlight turned down. From the
//  downloads room by hand, or by itself when that room is open, something
//  runs and nothing was pressed for the delay of the setting. Holding +
//  unlocks; it also unlocks once nothing downloads or installs. UI thread.
//

#pragma once

namespace lockscreen {

// From main, once the window is up: puts back a backlight that the last
// session left down (it died while locked), and starts watching.
void start();
// From main at the exit: the backlight goes back to what it was.
void shutdown();

// The downloads room's action. Nothing when nothing runs, or already locked.
void lock();
bool locked();
// Something downloads or installs (read at most once a second).
bool busy();
// From the downloads room's draw: it is open and is the activity in front.
void roomShown();

}  // namespace lockscreen
