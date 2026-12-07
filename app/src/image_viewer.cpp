//
//  image_viewer.cpp
//  Equinox
//

#include "image_viewer.hpp"

#include "look.hpp"

#include <algorithm>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kMargin = 48;
constexpr int kDimAlpha = 220;
} // namespace

void ImageViewer::close() {
    // A second touch during the fade would pop the room below too.
    if (closing)
        return;
    closing = true;
    Application::popActivity(TransitionAnimation::FADE);
}

ImageViewer* ImageViewer::shown = nullptr;

void ImageViewer::open(int texture, int width, int height) {
    if (texture <= 0 || width <= 0 || height <= 0 || shown)
        return;
    shown = new ImageViewer(texture, width, height);
    Application::pushActivity(new Activity(shown), TransitionAnimation::FADE);
}

bool ImageViewer::adopt(int texture) {
    if (!shown || shown->texture != texture || shown->owned)
        return false;
    shown->owned = true;
    return true;
}

ImageViewer::~ImageViewer() {
    if (shown == this)
        shown = nullptr;
    if (owned)
        nvgDeleteImage(Application::getNVGContext(), texture);
}

ImageViewer::ImageViewer(int texture, int width, int height)
    : Box(Axis::ROW), texture(texture), pixelWidth(width), pixelHeight(height) {
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);
    // The buttons go to the focused view. Unfocusable, the viewer left the
    // focus below it: B went to the list or the sheet under the veil, which
    // popped this activity in their place, and the viewer never closed.
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);

    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            close();
    }));

    registerAction("hints/back"_i18n, BUTTON_B, [this](View*) {
        close();
        return true;
    }, false, false, SOUND_BACK);
}

void ImageViewer::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                       FrameContext* ctx) {
    // Over the room: a dark veil, then the picture as large as it fits.
    look::rect(vg, x, y, width, height, nvgRGBA(0, 0, 0, kDimAlpha));

    const float boxW = std::max(1.0f, width - 2 * kMargin), boxH = std::max(1.0f, height - 2 * kMargin);
    const float k = std::min(boxW / pixelWidth, boxH / pixelHeight);
    const float w = pixelWidth * k, h = pixelHeight * k;
    look::picture(vg, texture, pixelWidth, pixelHeight, x + (width - w) / 2, y + (height - h) / 2, w, h,
                  getAlpha());

    Box::draw(vg, x, y, width, height, style, ctx);
}
