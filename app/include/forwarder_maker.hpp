//
//  forwarder_maker.hpp
//  Moonlight
//
//  Created by XITRIX on 23/01/2024.
//

#pragma once
#include <Settings.hpp>
#include <nanovg.h>

#include <optional>
#include <string>

#if defined(EQX_EMU_UI)
#include "Ports.hpp"
#include "emu/Console.hpp"
#include "emu/RomScan.hpp"
#endif

// A game on the Switch's HOME Menu.
struct Shortcut {
    std::string name, author;
    std::string program, args; // what it opens
    std::string cover;         // without one, the default icon; the program: its own icon
    // The whole cover stands on this colour. Without one, it fills the icon.
    std::optional<NVGcolor> wall;
};

Shortcut shortcutTo(const Host& host, const App& app);
#if defined(EQX_EMU_UI)
Shortcut shortcutTo(const emu::Console& console, const emu::RomEntry& rom);
Shortcut shortcutTo(const ports::Port& port, const std::string& program);
#endif

// Installs it, or replaces the same one, and says how it went.
void makeShortcut(const Shortcut& shortcut);
