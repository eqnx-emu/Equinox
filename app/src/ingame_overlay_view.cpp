//
//  ingame_overlay.cpp
//  Moonlight
//
//  Created by Даниил Виноградов on 29.05.2021.
//

#include "ingame_overlay_view.hpp"

#include "look.hpp"
#include "room_frame.hpp"
#include "settings_view.hpp"

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kPanelWidth = 600, kTopHeight = 88;
} // namespace

IngameOverlay::IngameOverlay(StreamingView* streamView, const std::string& group)
    : Box(Axis::ROW), title(streamView->getHost().hostname + ": " + streamView->getApp().name) {
    auto* menu = new SettingsView(group, streamView);
    menu->getDetails()->setVisibility(Visibility::GONE);
    menu->setWidth(kPanelWidth);
    menu->setMarginTop(kTopHeight);
    addView(menu);

    auto* outside = new Box();
    outside->setGrow(1);
    outside->addGestureRecognizer(new TapGestureRecognizer([](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            Application::popActivity();
    }));
    addView(outside);
    addView(new RoomHints());

    registerAction("hints/back"_i18n, BUTTON_B, [](View*) {
        Application::popActivity();
        return true;
    }, false, false, SOUND_BACK);
}

void IngameOverlay::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                         FrameContext* ctx) {
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y, kPanelWidth, height);
    nvgGlobalAlpha(vg, getAlpha());
    look::drawRoom(vg, look::current(), x, y);
    nvgRestore(vg);
    look::text(vg, look::elided(vg, title, 36, look::titleFont(), kPanelWidth - 84), x + 64, y + 66, 36,
               look::titleFont(), a(look::colorsOf(look::current()).ink));
    Box::draw(vg, x, y, width, height, style, ctx);
}
