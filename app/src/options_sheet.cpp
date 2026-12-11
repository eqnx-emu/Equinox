//
//  options_sheet.cpp
//  Equinox
//

#include "options_sheet.hpp"

#include "look.hpp"
#include "room_frame.hpp"
#include "room_list.hpp"

using namespace brls;
using namespace brls::literals;

namespace {
constexpr float kPanelWidth = 590, kTopHeight = 92;
// More rows than this do not all fit under the rows' fade and the footer from the normal anchor.
constexpr size_t kRowsAtAnchor = 4;

// A second tap while the sheet fades would pop it twice.
bool closing = false;

void closeThen(std::function<void()> action) {
    if (closing)
        return;
    closing = true;
    if (!action)
        action = [] {};
    Application::popActivity(TransitionAnimation::FADE, std::move(action));
}
} // namespace

void OptionsSheet::open(const std::string& title, std::vector<Item> items, size_t selected,
                        std::function<void()> onBack) {
    Application::pushActivity(new Activity(new OptionsSheet(title, std::move(items), selected, std::move(onBack))),
                              TransitionAnimation::FADE);
}

OptionsSheet::OptionsSheet(const std::string& title, std::vector<Item> options, size_t selected,
                           std::function<void()> back)
    : Box(Axis::ROW), title(title), items(std::move(options)), onBack(std::move(back)) {
    closing = false;
    setWidth(Application::contentWidth);
    setHeight(Application::contentHeight);

    auto* list = new RoomList();
    list->setWidth(kPanelWidth);
    list->row = [this](size_t i) {
        return RoomRow{items[i].label, items[i].sub, "", items[i].off, false, items[i].header};
    };
    list->onPick = [this](size_t i) { closeThen(items[i].action); };
    list->updateActionHint(BUTTON_A, "hints/ok"_i18n);
    list->setCount(items.size());
    list->select(selected, false);
    // A long sheet starts its rows higher, so the ones below the selected row clear the footer.
    if (items.size() > kRowsAtAnchor)
        list->raise(kTopHeight);
    addView(list);

    auto* outside = new Box();
    outside->setGrow(1);
    outside->addGestureRecognizer(new TapGestureRecognizer([](TapGestureStatus status, Sound*) {
        if (status.state == GestureState::END)
            closeThen(nullptr);
    }));
    addView(outside);
    addView(new RoomHints());

    // B closes this sheet and goes back to the one it came from; with none, it closes everything.
    registerAction("hints/back"_i18n, BUTTON_B, [this](View*) {
        closeThen(onBack);
        return true;
    }, false, false, SOUND_BACK);
}

void OptionsSheet::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                        FrameContext* ctx) {
    // The room again, over its own list, its tabs and its hints.
    const Rect parts[] = {{x, y, kPanelWidth, height},
                          {x, y, width, kTopHeight},
                          {x, y + look::kFloor, width, height - look::kFloor}};
    for (const Rect& part : parts) {
        nvgSave(vg);
        nvgIntersectScissor(vg, part.getMinX(), part.getMinY(), part.getWidth(), part.getHeight());
        nvgGlobalAlpha(vg, getAlpha());
        look::drawRoom(vg, look::current(), x, y);
        nvgRestore(vg);
    }
    look::text(vg, look::elided(vg, title, 36, look::titleFont(), 900), x + 64, y + 66, 36, look::titleFont(),
               a(look::colorsOf(look::current()).ink));
    Box::draw(vg, x, y, width, height, style, ctx);
}
