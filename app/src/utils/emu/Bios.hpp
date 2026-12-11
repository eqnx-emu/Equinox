#pragma once

#include <string>

namespace emu {

// The PS1 BIOS folder: sdmc:/equinox/bios (kDataRoot plus "/bios").
std::string biosDir(const std::string& root);

// Creates the BIOS folder when it is missing; true when it exists afterwards.
bool ensureBiosFolder(const std::string& root);

// True when `dir` holds a PS1 BIOS image: a regular file named scph*.bin, any case.
bool hasPsxBios(const std::string& dir);

}  // namespace emu
