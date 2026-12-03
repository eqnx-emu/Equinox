//
//  game_list_panel.cpp
//  Equinox
//

#include "game_list_panel.hpp"

#if defined(EQX_EMU_UI)

#include "Settings.hpp"
#include "emu/LibraryLog.hpp"
#include "library_widgets.hpp"
#include "look.hpp"
#include "options_sheet.hpp"

using namespace brls;
using namespace brls::literals;

namespace {
constexpr size_t kNoPlace = static_cast<size_t>(-1);
constexpr int kSortCount = 5;
constexpr float kLeft = 64, kTopLine = 112, kTopWidth = 480;

std::string sortName(int sort) {
    switch (sort) {
    case 1:
        return "library/sort/name_desc"_i18n;
    case 2:
        return "library/sort/year_asc"_i18n;
    case 3:
        return "library/sort/year_desc"_i18n;
    case 4:
        return "library/sort/genre"_i18n;
    default:
        return "library/sort/name_asc"_i18n;
    }
}
} // namespace

GameListPanel::GameListPanel() {
    sort = std::clamp(Settings::instance().library_sort(), 0, kSortCount - 1);

    list = new RoomList();
    list->setGrow(1);
    list->setCompact(Settings::instance().library_view() == 1);
    list->row = [this](size_t place) {
        const size_t index = shown[place];
        return RoomRow{items[index].name, place == list->index() && subtitle ? subtitle(index) : ""};
    };
    list->onMove = [this](size_t place) { setCurrent(shown[place]); };
    list->onPick = [this](size_t place) {
        if (onPlay)
            onPlay(shown[place]);
    };
    list->updateActionHint(BUTTON_A, "emu/play"_i18n);
    addView(list);

    registerAction("library/list/page_prev"_i18n, BUTTON_LB, [this](View*) {
        turnPage(-1);
        return true;
    }, true, true);
    registerAction("library/list/page_next"_i18n, BUTTON_RB, [this](View*) {
        turnPage(1);
        return true;
    }, true, true);
    registerAction("library/list/hint_search"_i18n, BUTTON_BACK, [this](View*) {
        openSearch();
        return true;
    });
    registerAction("library/list/download_all"_i18n, BUTTON_RT, [this](View*) {
        downloadAllOrCancel();
        return true;
    }, true);
}

GameListPanel::~GameListPanel() { *alive = false; }

void GameListPanel::turnPage(int direction) {
    const size_t size = list->pageSize(), at = list->index();
    list->select(direction > 0 ? at + size : at > size ? at - size : 0);
}

void GameListPanel::toggleMode() {
    const int view = Settings::instance().library_view() == 1 ? 0 : 1;
    list->setCompact(view == 1);
    Settings::instance().set_library_view(view);
    Settings::instance().save();
}

emu::PreparedOrder GameListPanel::orderRequest() const {
    emu::PreparedOrder request;
    request.query = query;
    request.sort = static_cast<emu::LibrarySort>(sort);
    return request;
}

void GameListPanel::setItems(std::vector<emu::LibraryItem> nextItems, emu::PreparedOrder prepared) {
    const bool hadCurrent = current.has_value();
    current.reset();
    items = std::move(nextItems);
    const bool ready = prepared.query == query && prepared.sort == static_cast<emu::LibrarySort>(sort);
    applyOrder(ready ? &prepared.shown : nullptr);
    if (hadCurrent && !current && onFocusGame)
        onFocusGame(std::nullopt);
}

void GameListPanel::setItem(size_t index, emu::LibraryItem item) {
    if (index >= items.size())
        return;
    const emu::LibraryItem& old = items[index];
    const bool sameOrder = old.name == item.name && old.year == item.year && old.genre == item.genre;
    items[index] = std::move(item);
    if (sameOrder)
        return;
    if (orderHeld)
        orderStale = true;
    else
        applyOrder();
}

void GameListPanel::holdOrder(bool hold) {
    orderHeld = hold;
    if (!hold && orderStale)
        applyOrder();
}

void GameListPanel::applyOrder(std::vector<size_t>* ready) {
    orderStale = false; // whatever setItem held back is in this order too
    shown = ready ? std::move(*ready)
                  : emu::libraryOrder(items, query, static_cast<emu::LibrarySort>(sort));
    shownAt.assign(items.size(), kNoPlace);
    for (size_t place = 0; place < shown.size(); place++)
        shownAt[shown[place]] = place;

    std::optional<size_t> next = current;
    if (next && shownAt[*next] == kNoPlace)
        next.reset();
    if (!next && !shown.empty())
        next = shown.front();
    list->setCount(shown.size());
    // Set first: the list must not report the move.
    setCurrent(next);
    if (next)
        list->select(shownAt[*next], false);
    applyBatch();
}

void GameListPanel::setCurrent(std::optional<size_t> next) {
    if (next == current)
        return;
    current = next;
    if (onFocusGame)
        onFocusGame(current);
}

void GameListPanel::selectGame(size_t index) {
    if (shown.empty()) {
        setCurrent(std::nullopt);
        return;
    }
    const size_t place = index < shownAt.size() && shownAt[index] != kNoPlace ? shownAt[index] : 0;
    setCurrent(shown[place]);
    list->select(place, false);
}

void GameListPanel::openSearch() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (*token)
                setQuery(text);
        },
        "library/list/search"_i18n, "", 64, query, 0);
}

void GameListPanel::setQuery(const std::string& text) {
    if (text == query)
        return;
    query = text;
    applyOrder();
}

void GameListPanel::openSort() {
    std::vector<OptionsSheet::Item> options;
    std::shared_ptr<bool> token = alive;
    for (int i = 0; i < kSortCount; i++)
        options.push_back({sortName(i), [this, token, i] {
                               if (*token)
                                   chooseSort(i);
                           }});
    OptionsSheet::open("library/list/sort_title"_i18n, std::move(options), sort);
}

void GameListPanel::chooseSort(int value) {
    if (value == sort)
        return;
    sort = value;
    Settings::instance().set_library_sort(sort);
    Settings::instance().save();
    applyOrder();
}

void GameListPanel::downloadAllOrCancel() {
    const Batch state = batchState();
    const auto& action = state == Batch::Running   ? onCancel
                         : state == Batch::Stopped ? onRetry
                                                   : onDownloadAll;
    if (state != Batch::Done && action)
        action();
}

void GameListPanel::setBatch(bool isRunning, size_t done, size_t total, int percent, size_t withoutData) {
    running = isRunning;
    batchDone = done;
    batchTotal = total;
    batchPercent = std::clamp(percent, 0, 100);
    missing = withoutData;
    if (running)
        stopped.reset();
    applyBatch();
}

void GameListPanel::setBatchStopped(std::optional<emu::DataStop> stop) {
    if (stop && (*stop == emu::DataStop::None || *stop == emu::DataStop::Cancelled))
        stop.reset();
    stopped = stop;
    applyBatch();
}

GameListPanel::Batch GameListPanel::batchState() const {
    if (running)
        return Batch::Running;
    if (stopped)
        return Batch::Stopped;
    return missing == 0 ? Batch::Done : Batch::Idle;
}

std::string GameListPanel::batchActionLabel() const {
    const Batch state = batchState();
    return state == Batch::Running   ? "common/cancel"_i18n
           : state == Batch::Stopped ? "library/details/retry"_i18n
                                     : "library/list/download_all"_i18n;
}

bool GameListPanel::batchActionAvailable() const {
    return batchState() != Batch::Done && !items.empty();
}

void GameListPanel::applyBatch() {
    setActionAvailable(BUTTON_RT, batchActionAvailable());
}

std::string GameListPanel::topLine() const {
    if (scanning)
        return "emu/scanning"_i18n;
    if (running)
        return brls::getStr("library/list/running", std::min(batchDone + 1, batchTotal), batchTotal,
                            batchPercent);
    if (stopped)
        return brls::getStr("library/list/stopped", libraryStopText(*stopped));
    std::string text = shown.size() != items.size()
                           ? brls::getStr("library/list/count_filtered", shown.size(), items.size())
                       : items.size() == 1 ? "library/list/count_one"_i18n
                                           : brls::getStr("library/list/count_many", items.size());
    if (!query.empty())
        text += "  ·  “" + query + "”";
    return notice.empty() ? text : text + "  ·  " + notice;
}

void GameListPanel::draw(NVGcontext* vg, float x, float y, float width, float height, Style style,
                         FrameContext* ctx) {
    const NVGcolor ink = look::colorsOf(look::current()).ink;
    look::text(vg, look::elided(vg, topLine(), 20, look::textFont(), kTopWidth), x + kLeft, y + kTopLine, 20,
               look::textFont(), a(look::fade(ink, 0.85f)));
    if (running) {
        look::rect(vg, x + kLeft, y + kTopLine + 10, 320, 5, a(look::fade(ink, 0.25f)));
        look::rect(vg, x + kLeft, y + kTopLine + 10, 320 * batchPercent / 100.0f, 5, a(ink));
    }
    if (shown.empty() && !query.empty()) {
        const std::vector<std::string> lines = look::wrapped(
            vg, brls::getStr("library/list/none", query), 40, look::titleFont(), kTopWidth, 3);
        for (size_t i = 0; i < lines.size(); i++)
            look::text(vg, lines[i], x + kLeft, y + 330 + i * 44, 40, look::titleFont(), a(ink));
    }
    Box::draw(vg, x, y, width, height, style, ctx);
}

#endif // EQX_EMU_UI
