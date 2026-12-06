//
//  IntroTimeline.hpp
//  Equinox
//
//  The way into a game, in seconds from its first frame: the name's strips
//  rise, breathe while the game opens and slide away once it shows.
//

#pragma once

#include <algorithm>
#include <cmath>

namespace intro {
constexpr float kRiseTime = 0.32f, kRiseStep = 0.03f;
constexpr float kEntrance = kRiseTime + 6 * kRiseStep; // the seventh strip is up
constexpr float kOutTime = 0.56f;
constexpr float kSlow = 10;                         // then it says it is still connecting
constexpr float kBreath = 2.4f, kBreathStep = 0.12f; // one breath, and the wave across the strips
constexpr float kCoverFade = 0.2f;                  // emulators and ports: to one colour

// When the strips start to leave, given when the game showed: never halfway
// up. With reduced motion they go at once.
inline float leaveAt(float shown, bool still) {
    return still ? shown : std::max(shown, kEntrance);
}

// How far up strip `i`'s letter is while waiting, 0 to 1: from rest, one
// strip after the other.
inline float breath(float t, int i) {
    const float s = std::sin(3.14159265f * std::max(0.0f, t - kEntrance - i * kBreathStep) / kBreath);
    return s * s;
}
} // namespace intro
