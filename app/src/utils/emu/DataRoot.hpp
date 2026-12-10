#pragma once

namespace emu {

// Where Equinox keeps ROMs, covers, emulators and its queue. Off the Switch
// (the unit tests), a folder next to where the test runs stands in for it.
#if defined(PLATFORM_SWITCH)
constexpr const char* kDataRoot = "sdmc:/equinox";
#else
constexpr const char* kDataRoot = "equinox-data";
#endif

}  // namespace emu
