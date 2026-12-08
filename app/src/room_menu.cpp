//
//  room_menu.cpp
//  Equinox
//

#include "room_menu.hpp"

#include "look.hpp"

#include <algorithm>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kHeader = 88, kAnchor = 372;
constexpr float kLeft = 64, kTopLine = 112, kTopWidth = 480;
constexpr int kSettleMs = 350;
} // namespace

RoomMenu::RoomMenu(bool underHeader) : Box(Axis::COLUMN), lift(underHeader ? kHeader : 0) {
    details = new RoomDetails();
    details->setPositionTop(-lift);
    addView(details);

    list = new RoomList();
    list->setGrow(1);
    list->setAnchor(kAnchor - lift);
    list->row = [this](size_t i) {
        RoomRow row = items[i].row;
        row.fixed = !items[i].side;
        return row;
    };
    list->onMove = [this](size_t) {
        if (!filling)
            moved(true);
    };
    // A copy: the rows may be replaced by what it does.
    list->onPick = [this](size_t i) {
        if (const auto pick = items[i].pick)
            pick();
    };
    list->onSide = [this](size_t i, int direction) {
        const auto side = items[i].side;
        if (side)
            side(direction);
        return side != nullptr;
    };
    list->onAside = [this](float by) { return details->scrollBy(by); };
    list->onTapAside = [this](Point point) { details->openPictureAt(point); };
    addView(list);
}

RoomMenu::~RoomMenu() { *alive = false; }

std::string RoomMenu::selected() const { return items.empty() ? "" : items[list->index()].key; }

void RoomMenu::setItems(std::vector<RoomItem> next) {
    const std::string key = selected();
    items = std::move(next);
    filling = true;
    list->setCount(items.size());
    for (size_t i = 0; i < items.size(); i++)
        if (items[i].key == key && i != list->index())
            list->select(i, false);
    filling = false;
    moved(selected() != key);
}

void RoomMenu::select(const std::string& key) {
    for (size_t i = 0; i < items.size(); i++)
        if (items[i].key == key)
            list->select(i, false);
}

void RoomMenu::setValue(const std::string& key, const std::string& value) {
    for (RoomItem& item : items)
        if (item.key == key)
            item.row.value = value;
}

void RoomMenu::refresh() {
    if (!items.empty())
        details->show(items[list->index()].info ? items[list->index()].info() : RoomInfo{}, false);
}

void RoomMenu::moved(bool fresh) {
    if (items.empty()) {
        details->clear();
        return;
    }
    const RoomItem& item = items[list->index()];
    details->show(item.info ? item.info() : RoomInfo{}, fresh);
    list->updateActionHint(BUTTON_A, item.hint.empty() ? "hints/ok"_i18n : item.hint);
    list->setActionAvailable(BUTTON_A, item.pick && !item.row.off);
    Application::getGlobalHintsUpdateEvent()->fire();
    if (onMove)
        onMove();
    if (!fresh || !onSettled)
        return;
    std::shared_ptr<bool> token = alive;
    const unsigned wanted = ++settling;
    brls::delay(kSettleMs, [this, token, wanted] {
        if (*token && wanted == settling)
            onSettled();
    });
}

void RoomMenu::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                    FrameContext* ctx) {
    if (!top.empty())
        look::text(vg, look::elided(vg, top, 20, look::textFont(), kTopWidth), x + kLeft, y + kTopLine - lift, 20,
                   look::textFont(), a(look::fade(look::colorsOf(look::current()).ink, 0.85f)));
    Box::draw(vg, x, y, width, height, style, ctx);
}
