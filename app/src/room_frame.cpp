//
//  room_frame.cpp
//  Equinox
//

#include "room_frame.hpp"

#include "launch_intro.hpp"

#include <algorithm>
#include <set>

using namespace brls;

std::string buttonName(int button) {
    switch (InputManager::mapControllerState(static_cast<ControllerButton>(button))) {
    case BUTTON_A:
        return "A";
    case BUTTON_B:
        return "B";
    case BUTTON_X:
        return "X";
    case BUTTON_Y:
        return "Y";
    case BUTTON_LB:
        return "L";
    case BUTTON_RB:
        return "R";
    case BUTTON_LT:
        return "ZL";
    case BUTTON_RT:
        return "ZR";
    case BUTTON_START:
        return "+";
    case BUTTON_BACK:
        return "−";
    case BUTTON_LSB:
        return "L3";
    case BUTTON_NAV_LEFT:
    case BUTTON_NAV_RIGHT:
        return "< >";
    default:
        return "";
    }
}

void drawButton(NVGcontext* vg, const std::string& name, float x, float y, float width, NVGcolor square,
                NVGcolor letter) {
    look::rect(vg, x, y, width, kHintSquare, square);
    look::text(vg, name, x + width / 2, y + 25.5f, 24, look::boldFont(), letter, NVG_ALIGN_CENTER);
}

namespace {

constexpr float kSide = 64;

int place(int button) {
    const int order[] = {BUTTON_A, BUTTON_X, BUTTON_Y};
    const auto found = std::find(std::begin(order), std::end(order), button);
    if (found != std::end(order))
        return static_cast<int>(found - std::begin(order));
    return button == BUTTON_B ? 9 : 5;
}

class RoomHint : public Box {
  public:
    explicit RoomHint(std::shared_ptr<Action> action)
        : action(action), name(buttonName(action->getButton())) {
        NVGcontext* vg = Application::getNVGContext();
        label = action->getHintText();
        square = std::max(kHintSquare, look::measure(vg, name, 24, look::boldFont()) + 14);
        setWidth(square + 12 + look::measure(vg, label, 23, look::textFont()) + 30);
        setHeight(60);
        addGestureRecognizer(new TapGestureRecognizer(this, [this] {
            const std::shared_ptr<Action> keep = this->action;
            keep->getActionListener()(this);
        }));
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
              FrameContext* ctx) override {
        const look::Colors c = look::colorsOf(look::current());
        drawButton(vg, name, x, y + 13, square, a(c.ink), a(c.floor));
        look::text(vg, label, x + square + 12, y + 38.5f, 23, look::textFont(), a(c.ink));
    }

  private:
    std::shared_ptr<Action> action;
    std::string name, label;
    float square = kHintSquare;
};

} // namespace

RoomHints::RoomHints() : Box(Axis::ROW) {
    setPositionType(PositionType::ABSOLUTE);
    setPositionLeft(kSide);
    setPositionBottom(40);
    setHeight(60);
    hintsChanged = Application::getGlobalHintsUpdateEvent()->subscribe([this] { stale = true; });
    runLoop = Application::getRunLoopEvent()->subscribe([this] {
        if (stale)
            fill();
#if !defined(PLATFORM_SWITCH)
        readKeyboard();
#endif
    });
}

RoomHints::~RoomHints() {
    Application::getGlobalHintsUpdateEvent()->unsubscribe(hintsChanged);
    Application::getRunLoopEvent()->unsubscribe(runLoop);
}

#if !defined(PLATFORM_SWITCH)
// Borealis gives a keyboard the arrows, A (Enter) and B (Esc).
void RoomHints::readKeyboard() {
    static const std::pair<BrlsKeyboardScancode, ControllerButton> keys[] = {
        {BRLS_KBD_KEY_X, BUTTON_X},         {BRLS_KBD_KEY_Y, BUTTON_Y},       {BRLS_KBD_KEY_Q, BUTTON_LB},
        {BRLS_KBD_KEY_E, BUTTON_RB},        {BRLS_KBD_KEY_Z, BUTTON_LT},      {BRLS_KBD_KEY_C, BUTTON_RT},
        {BRLS_KBD_KEY_MINUS, BUTTON_BACK}, {BRLS_KBD_KEY_EQUAL, BUTTON_START}, {BRLS_KBD_KEY_V, BUTTON_LSB}};
    static std::set<int> held;
    View* focus = focusHere();
    if (!focus)
        return;
    for (const auto& [key, button] : keys) {
        if (!Application::getPlatform()->getInputManager()->getKeyboardKeyState(key)) {
            held.erase(key);
            continue;
        }
        if (!held.insert(key).second)
            continue;
        for (View* view = focus; view; view = view->getParent())
            for (const std::shared_ptr<Action> action : view->getActions())
                if (action->getType() == ACTION_GAMEPAD && action->getButton() == button && action->isAvailable() &&
                    action->getActionListener()(view))
                    return;
    }
}
#endif

// The focus, unless it is in another activity: that one has its own hints.
View* RoomHints::focusHere() {
    View* focus = Application::getCurrentFocus();
    return focus && focus->getParentActivity() == getParentActivity() ? focus : nullptr;
}

void RoomHints::fill() {
    View* focus = focusHere();
    focused |= focus != nullptr;
    // Under the intro: the hints are there when it ends.
    if (!focused && getParentActivity())
        focus = getParentActivity()->getDefaultFocus();
    if (!focus)
        return;
    stale = false;
    std::set<int> seen;
    std::vector<std::shared_ptr<Action>> actions;
    for (View* view = focus; view; view = view->getParent())
        for (const std::shared_ptr<Action>& action : view->getActions()) {
            if (action->getType() != ACTION_GAMEPAD || action->isHidden() || !action->isAvailable() ||
                action->getHintText().empty() || buttonName(action->getButton()).empty())
                continue;
            if (seen.insert(action->getButton()).second)
                actions.push_back(action);
        }
    std::stable_sort(actions.begin(), actions.end(), [](const auto& a, const auto& b) {
        return place(a->getButton()) < place(b->getButton());
    });
    clearViews();
    for (const std::shared_ptr<Action>& action : actions)
        addView(new RoomHint(action));
}

void RoomFrame::setup() {
    // The room is painted in draw(); the footer keeps the space of the hints.
    setBackground(ViewBackground::NONE);
    setFooterVisibility(Visibility::INVISIBLE);
    getHeader()->setLineBottom(0);
    if (View* title = getView("brls/applet_frame/title_label"))
        title->setAlpha(0);
    addView(new RoomHints());
}

void RoomFrame::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                     FrameContext* ctx) {
    drawWall(vg, x, y);
    if (contentView && getHeader()->getVisibility() != Visibility::GONE)
        look::text(vg, look::elided(vg, contentView->getAppletFrameItem()->title, 36, look::titleFont(), 760),
                   x + kSide, y + 66, 36, look::titleFont(), look::colorsOf(look::current()).ink);
    AppletFrame::draw(vg, x, y, width, height, style, ctx);
    LaunchIntro::drawCover(vg);
}
