//
//  library_widgets.hpp
//  Equinox
//
//  Texts shared by the console rooms.
//

#pragma once

#include "emu/GameDataJob.hpp"

#include <string>

// Why a download stopped, as a sentence ending in a full stop. Empty for
// None and Cancelled.
std::string libraryStopText(emu::DataStop stop);
