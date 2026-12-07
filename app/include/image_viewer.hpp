//
//  image_viewer.hpp
//  Equinox
//
//  A cover or a screenshot shown as large as the screen allows, over the
//  room. A touch or B closes it. The texture belongs to the room behind it:
//  the viewer draws it and never frees it.
//

#pragma once

#include <borealis.hpp>

class ImageViewer : public brls::Box {
  public:
    // texture: a NanoVG image of the room's details; width and height: its pixels.
    static void open(int texture, int width, int height);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    bool isTranslucent() override { return true; }

  private:
    ImageViewer(int texture, int width, int height);

    int texture, pixelWidth, pixelHeight;
};
