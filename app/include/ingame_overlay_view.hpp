//
//  ingame_overlay.hpp
//  Moonlight
//
//  Created by Даниил Виноградов on 29.05.2021.
//

#pragma once

#include "streaming_view.hpp"

#include <borealis.hpp>

// The settings that can change while a game streams, beside the game.
class IngameOverlay : public brls::Box {
  public:
    // group: what SettingsView shows; "stream" is the game's own menu.
    explicit IngameOverlay(StreamingView* streamView, const std::string& group = "stream");

    bool isTranslucent() override { return true; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

  private:
    std::string title;
};
