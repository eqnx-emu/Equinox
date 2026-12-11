//
//  look_palette.hpp
//  Equinox
//
//  The rooms' colours and the contrast rules of the dark theme, as plain maths
//  so the tests can check them without the UI (see look.cpp for the drawing).
//
//  Dark theme: every room has the same neutral wall. A room is told apart by
//  its colour: its name is painted in it, and a stripe of it runs along the top.
//

#pragma once

#include <algorithm>
#include <cmath>
#include <string>

namespace look::palette {

struct Room {
    const char* id;
    unsigned wall, letters, floor, ink;
};

// "pc" is the fallback for an unknown room.
inline constexpr Room kRooms[] = {
    {"pc", 0xd63a22, 0xe04e36, 0xb02c17, 0xffffff},
    {"switch", 0x3fd6a3, 0x5cdfb3, 0x22b584, 0x00261a},
    {"hosts", 0xff9d42, 0xffad60, 0xe58125, 0x2d1100},
    {"emulators", 0x7a2e8e, 0x8a3d9e, 0x5f206f, 0xffffff},
    {"ports", 0xb6d94c, 0xc3e163, 0x9cc033, 0x1c2600},
    {"snes", 0x4350d6, 0x525fe2, 0x323db3, 0xffffff},
    {"gba", 0xffc22b, 0xffcd50, 0xeba80c, 0x2a1a00},
    {"gbc", 0xff7aa8, 0xff8cb5, 0xee5f92, 0x33061a},
    {"nes", 0xb8b6b0, 0xc6c4be, 0x9e9c96, 0x1c1b19},
    {"ps1", 0x0b7f63, 0x17906f, 0x06634c, 0xffffff},
    {"md", 0x24242c, 0x34343e, 0x18181e, 0xffffff},
    {"sms", 0x1f66d1, 0x3a7ade, 0x1550ad, 0xffffff},
    {"gg", 0x8c8e99, 0x9b9da7, 0x72747f, 0x14151a},
    {"home", 0xf4f0e6, 0xe6e0d0, 0xd9d1bd, 0x1d1a14},
    {"downloads", 0x1cb0cc, 0x38bdd6, 0x1192ab, 0x00212a},
    {"library", 0x8a2846, 0x9a3856, 0x6e1d36, 0xffffff},
    {"settings", 0xb9a5f3, 0xc7b7f7, 0x9d87e2, 0x1b0e44},
};

// Colours in 0..255, as the distance between two colours is measured (the
// largest distance is 442).
struct Rgb {
    float r, g, b;
};

inline Rgb rgbOf(unsigned hex) {
    return {float((hex >> 16) & 255), float((hex >> 8) & 255), float(hex & 255)};
}

inline float distance(Rgb a, Rgb b) {
    return std::sqrt((a.r - b.r) * (a.r - b.r) + (a.g - b.g) * (a.g - b.g) + (a.b - b.b) * (a.b - b.b));
}

// a towards b by t (0 is a, 1 is b).
inline Rgb mix(Rgb a, Rgb b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

// The colour of ink at `alpha` over a wall, as the drawing composes it.
inline Rgb over(Rgb ink, Rgb wall, float alpha) { return mix(wall, ink, alpha); }

// WCAG relative luminance, 0 to 1.
inline float luminance(Rgb c) {
    auto channel = [](float v) {
        v /= 255;
        return v <= 0.03928f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * channel(c.r) + 0.7152f * channel(c.g) + 0.0722f * channel(c.b);
}

// WCAG contrast ratio, 1 to 21.
inline float contrast(Rgb a, Rgb b) {
    const float la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}

// Dark theme: the one wall, and the ink on it.
inline constexpr Rgb kDarkWall{20, 19, 26};
inline constexpr Rgb kDarkInk{245, 243, 250};

// An inactive tab is its room's ink at this alpha over the wall; the active tab
// is full ink with its bar. The alpha keeps the two apart. Dark: 55% of white on
// the dark wall is 5.7:1. Light: 80% is 3.5:1 or more in every room (large text,
// 3:1), and 4.5:1 in 13 of 17 rooms.
inline constexpr float kDarkInactiveTab = 0.55f;
inline constexpr float kLightInactiveTab = 0.80f;

// The room's colour on the dark wall: the name and the stripe. A dark room
// colour is lifted towards white until the name is 3:1 on the wall, and the
// hue stays otherwise.
inline constexpr float kNameContrast = 3.0f;
inline Rgb accentOnDark(unsigned wall) {
    const Rgb raw = rgbOf(wall);
    for (int i = 0; i <= 100; i++) {
        const Rgb c = mix(raw, Rgb{255, 255, 255}, i / 100.0f);
        if (contrast(c, kDarkWall) >= kNameContrast)
            return c;
    }
    return {255, 255, 255};
}

// The room with that id, or the fallback.
inline const Room& roomOf(const std::string& id) {
    const Room* found = &kRooms[0];
    for (const Room& room : kRooms)
        if (id == room.id)
            found = &room;
    return *found;
}

} // namespace look::palette
