#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "IntroTimeline.hpp"

TEST_CASE("the entrance takes at most half a second") {
    CHECK(intro::kEntrance <= 0.5f + 1e-6f);
}

TEST_CASE("the strips never leave halfway up") {
    CHECK(intro::leaveAt(0, false) == doctest::Approx(intro::kEntrance));
    CHECK(intro::leaveAt(0.2f, false) == doctest::Approx(intro::kEntrance));
    CHECK(intro::leaveAt(4.5f, false) == doctest::Approx(4.5f));
}

TEST_CASE("with reduced motion they leave when the game shows") {
    CHECK(intro::leaveAt(0.2f, true) == doctest::Approx(0.2f));
}

TEST_CASE("breathing starts from rest, strip after strip") {
    for (int i = 0; i < 7; i++)
        CHECK(intro::breath(intro::kEntrance, i) == doctest::Approx(0));
    const float t = intro::kEntrance + 0.3f;
    CHECK(intro::breath(t, 0) > intro::breath(t, 1));
    CHECK(intro::breath(t, 6) == doctest::Approx(0));
    for (float s = 0; s < 30; s += 0.05f)
        CHECK((intro::breath(s, 3) >= 0 && intro::breath(s, 3) <= 1));
}
