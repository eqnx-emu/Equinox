//
//  name_strips.hpp
//  Equinox
//
//  The seven strips in the rooms' colours that spell the name, in the opening
//  splash and on the way into a game.
//

#pragma once

#include <nanovg.h>

namespace strips {
constexpr int kCount = 7;

float progress(float t, float from, float length);
// CSS cubic-bezier.
float ease(float k, float x1, float y1, float x2, float y2);
float slowing(float k);
// How far they have slid away to the right.
float leaving(float k);

// Behind them while they rise.
NVGcolor backdrop();

// Strip `i`, its letter `lift` pixels up. The first one is in the colours of
// the room the user is in.
void draw(NVGcontext* vg, int i, float x, float y, float alpha = 1, float lift = 0);
} // namespace strips
