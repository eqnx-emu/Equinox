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
// The panel's right corners.
constexpr float kPanelRadius = 24;
// Black over the room behind: at 45% its text stays at 5.3:1 on the wall, at 65% under 3:1.
constexpr float kVeil = 0.65f;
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
    // The room behind dims under a veil; the panel is its own surface, the room's floor colour, down to the floor.
    nvgSave(vg);
    nvgGlobalAlpha(vg, getAlpha());
    look::rect(vg, x, y, width, look::kFloor, nvgRGBAf(0, 0, 0, kVeil));
    // The footer is the room's own, so the library's hints under it stay covered, as on the other sheets.
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y + look::kFloor, width, height - look::kFloor);
    look::drawRoom(vg, look::current(), x, y);
    nvgRestore(vg);
    nvgBeginPath(vg);
    nvgRoundedRectVarying(vg, x, y, kPanelWidth, look::kFloor, 0, kPanelRadius, kPanelRadius, 0);
    nvgFillColor(vg, look::colorsOf(look::current()).floor);
    nvgFill(vg);
    nvgRestore(vg);
    look::text(vg, look::elided(vg, title, 36, look::titleFont(), kPanelWidth - 128), x + 64, y + 66, 36,
               look::titleFont(), a(look::colorsOf(look::current()).ink));
    Box::draw(vg, x, y, width, height, style, ctx);
}
