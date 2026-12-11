//
//  look.hpp
//  Equinox
//
//  The channels look: every part of the app is a room with its own flat
//  colours and its name painted on the wall. Everything here is drawn in a
//  1280x720 space.
//

#pragma once

#include <borealis.hpp>

#include <string>
#include <vector>

namespace look {

constexpr float kWidth = 1280, kHeight = 720;
constexpr float kFloor = 598; // where the wall ends

struct Colors {
    NVGcolor wall, letters, floor, ink;
    // Dark rooms: the wall is shared, and the room's colour (letters) is drawn
    // as a stripe along its top.
    bool stripe = false;
    // The alpha of an inactive tab's name (see look_palette.hpp).
    float inactive = 1.0f;
};

// room: "home", "pc", "switch", "hosts", "emulators", a console's slug, "ports",
// "library", "downloads", "settings".
Colors colorsOf(const std::string& room);

// The room the user is in: the theme's colours become its own, so dialogs and
// every view made from now on match it.
void enter(const std::string& room);
const std::string& current();
// The room's name, in capitals.
std::string wallName(const std::string& room);

void loadFonts();
int titleFont();      // Big Shoulders Black
int titleThinFont();  // Big Shoulders Bold
int textFont();       // Hanken Grotesk SemiBold
int boldFont();       // Hanken Grotesk Bold

NVGcolor fade(NVGcolor color, float alpha);
float mix(float a, float b, float k);
float easeOut(float x);
void spring(float& x, float& speed, float target, float stiffness, float dt);

void rect(NVGcontext* vg, float x, float y, float w, float h, NVGcolor color);
// Fills the place, cutting what does not fit. tw and th: the texture's size.
void picture(NVGcontext* vg, int texture, float tw, float th, float x, float y, float w, float h, float alpha);
// raster: the size the glyphs are made at; text that grows reuses them.
// Returns the width.
float text(NVGcontext* vg, const std::string& s, float x, float y, float size, int font,
           NVGcolor color, int align = NVG_ALIGN_LEFT, float raster = 0);
float measure(NVGcontext* vg, const std::string& s, float size, int font);
// The text cut with "…" to fit the width.
std::string elided(NVGcontext* vg, const std::string& s, float size, int font, float width);
// Up to `lines` lines, the last one cut with "…".
std::vector<std::string> wrapped(NVGcontext* vg, const std::string& s, float size, int font,
                                 float width, size_t lines);

// Centred, as a shape: for letters too big for the glyph atlas.
void shape(NVGcontext* vg, const std::string& s, float x, float y, float size, NVGcolor color);

// The room itself: wall, name and floor. shift moves the name slower than the
// wall while the camera goes by.
void drawRoom(NVGcontext* vg, const std::string& room, float x, float y, float shift = 0);

} // namespace look
