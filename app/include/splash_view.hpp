//
//  splash_view.hpp
//  Equinox
//

#pragma once

#include <borealis.hpp>

// Opening animation, shown once over the home when the app starts. Seven strips
// in the rooms' colours spell the name, then slide away and leave the home. Any
// button or a tap skips it.
class SplashView : public brls::Box {
  public:
    explicit SplashView(brls::View* home);

    // Pushes the splash over whatever activity is on top.
    static void show();

    bool isTranslucent() override { return true; }
    brls::View* getDefaultFocus() override { return this; }
    void draw(NVGcontext* vg, float x, float y, float width, float height,
              brls::Style style, brls::FrameContext* ctx) override;

  private:
    brls::View* home; // under this, all through the animation
    brls::Time start = 0;
    bool closing = false;

    void finish();
};
