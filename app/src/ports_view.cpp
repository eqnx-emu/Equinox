//
//  ports_view.cpp
//  Equinox
//

#include "ports_view.hpp"

#if defined(EQX_EMU_UI)

#include "HttpDownload.hpp"
#include "download_service.hpp"
#include "emu/Library.hpp"
#include "emu/PathUtf8.hpp"
#include "emulators.hpp"
#include "forwarder_maker.hpp"
#include "helper.hpp"
#include "launch_intro.hpp"
#include "options_sheet.hpp"

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#endif

#include <algorithm>
#include <filesystem>

using namespace brls;
using namespace brls::literals;

namespace {
constexpr long kCatalogTimeout = 30;

bool onCard(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(emu::fromUtf8(path), ec);
}

void openProgram(const std::string& program) {
#if defined(PLATFORM_SWITCH)
    const std::string path = ports::kCard + ("/" + program);
    if (!envHasNextLoad()) {
        showError("emu/cannot_launch"_i18n);
        return;
    }
    // Hands over once the downloads have stopped and the screen is covered.
    auto ready = std::make_shared<int>(0);
    auto go = [path, ready] {
        if (++*ready < 2)
            return;
        if (R_FAILED(envSetNextLoad(path.c_str(), ("\"" + path + "\"").c_str()))) {
            LaunchIntro::uncover();
            DownloadService::instance().resumeAll();
            showError("emu/cannot_launch"_i18n);
            return;
        }
        romfsExit();
        Application::quit();
    };
    DownloadService::instance().suspend(go);
    LaunchIntro::cover(go);
#else
    Application::notify(program);
#endif
}

std::string whyFailed(emu::DlResult result) {
    return result == emu::DlResult::Transient ? "emu/error_network"_i18n : "ports/bad_package"_i18n;
}
} // namespace

PortsView::PortsView() : refresher([this] { fill(); }) {
    for (const ports::Port* port : ports::known())
        readRecord(port->id);
    token = DownloadService::instance().subscribe([this](const DlEvent& event) {
        const std::string prefix = emu::portId("");
        if (event.id.rfind(prefix, 0) != 0)
            return;
        const std::string id = event.id.substr(prefix.size());
        if (event.state == emu::DlState::Failed)
            failures[id] = event.result;
        if (event.state == emu::DlState::Done && event.result == emu::DlResult::Done)
            readRecord(id);
    });
    registerAction("hosts/options"_i18n, BUTTON_START, [this](View*) {
        openOptions();
        return true;
    });
    registerAction("library/list/hint_search"_i18n, BUTTON_BACK, [this](View*) {
        openSearch();
        return true;
    });
    const auto page = [this](int direction) {
        return [this, direction](View*) { return turnPage(direction); };
    };
    registerAction("", BUTTON_NAV_LEFT, page(-1), true, true, SOUND_FOCUS_CHANGE);
    registerAction("library/list/page"_i18n, BUTTON_NAV_RIGHT, page(1), false, true, SOUND_FOCUS_CHANGE);
    onMove = [this] { setActionAvailable(BUTTON_START, changeable(selected()) || playable(selected())); };
    onSettled = [this] { loadImage(); };
    refresher.now();
    loadCatalog();
}

PortsView::~PortsView() { DownloadService::instance().unsubscribe(token); }

void PortsView::readRecord(const std::string& id) {
    const auto record = ports::installed(id);
    if (!record)
        return;
    if (onCard(ports::kCard + ("/" + record->program)))
        programs[id] = record->program;
    installed[id] = *record;
}

void PortsView::openSearch() {
    std::shared_ptr<bool> token = alive;
    Application::getImeManager()->openForText(
        [this, token](const std::string& text) {
            if (!*token)
                return;
            query = text;
            setItems({}); // from the first one found
            fill();
        },
        "library/list/search"_i18n, "", 64, query, 0);
}

void PortsView::draw(NVGcontext* vg, float x, float y, float width, float height, Style style, FrameContext* ctx) {
    refresher.tick();
    RoomMenu::draw(vg, x, y, width, height, style, ctx);
}

// MARK: - From the Homebrew App Store

void PortsView::loadCatalog() {
    state = Catalog::Loading;
    fill();
    std::shared_ptr<bool> token = alive;
    brls::async([this, token] {
        std::string body, error;
        std::map<std::string, ports::Package> found;
        if (httpGetToString(ports::kCatalogUrl, body, kCatalogTimeout, error))
            found = ports::parseCatalog(body);
        std::map<std::string, std::string> there;
        for (const auto& [id, package] : found)
            if (onCard(ports::kCard + ("/" + package.program)))
                there[id] = package.program;
        brls::sync([this, token, found = std::move(found), there = std::move(there)] {
            if (!*token)
                return;
            packages = found;
            programs.insert(there.begin(), there.end());
            state = found.empty() ? Catalog::Offline : Catalog::Ready;
            fill();
            loadImage();
        });
    });
}

void PortsView::loadImage() {
    const std::string id = selected();
    if (state != Catalog::Ready || !packages.count(id) || onCard(ports::imagePath(id)) ||
        !imagesAsked.insert(id).second)
        return;
    std::shared_ptr<bool> token = alive;
    brls::async([this, token, id] {
        const std::string path = ports::imagePath(id), part = path + ".part";
        std::error_code ec;
        std::filesystem::create_directories(emu::fromUtf8(path).parent_path(), ec);
        std::string error;
        if (httpGetToFile(ports::imageUrl(id), part, kCatalogTimeout, nullptr, error))
            std::filesystem::rename(emu::fromUtf8(part), emu::fromUtf8(path), ec);
        else
            std::filesystem::remove(emu::fromUtf8(part), ec);
        brls::sync([this, token] {
            if (*token)
                refresh();
        });
    });
}

// MARK: - Rows

const ports::Package* PortsView::packageOf(const std::string& id) const {
    const auto found = packages.find(id);
    return found == packages.end() ? nullptr : &found->second;
}

const emu::DlGroup* PortsView::downloadOf(const std::string& id) const {
    for (const emu::DlGroup& group : shown.groups)
        if (group.kind == emu::DlKind::Port && group.group == id)
            return &group;
    return nullptr;
}

bool PortsView::updateWaiting(const std::string& id) const {
    const auto record = installed.find(id);
    const ports::Package* package = packageOf(id);
    return record != installed.end() && package && package->version != record->second.version;
}

bool PortsView::changeable(const std::string& id) const {
    return installed.count(id) && !downloadOf(id) && !removing.count(id);
}

bool PortsView::playable(const std::string& id) const { return programs.count(id) && !removing.count(id); }

RoomItem PortsView::itemOf(const ports::Port& port) {
    const std::string id = port.id;
    const auto program = programs.find(id);
    const ports::Package* package = packageOf(id);
    const emu::DlGroup* download = downloadOf(id);
    const auto service = [](void (DownloadService::*call)(const std::string&), const std::string& id) {
        return [call, id] { (DownloadService::instance().*call)(emu::portId(id)); };
    };

    RoomItem item;
    item.key = id;
    item.row.title = port.title;
    item.row.fixed = true;
    std::string note;
    if (removing.count(id)) {
        item.row.value = "ports/removing"_i18n;
    } else if (download && download->running + download->queued > 0) {
        item.row.value = download->running > 0
                             ? brls::getStr("downloads/percent", (int)(refresher.progressOf(*download) * 100))
                             : "downloads/short/queued"_i18n;
        item.hint = "downloads/action/pause"_i18n;
        item.pick = service(&DownloadService::pause, id);
    } else if (download && download->failed > 0) {
        item.row.value = "downloads/short/failed"_i18n;
        note = whyFailed(failures.count(id) ? failures[id] : emu::DlResult::Transient);
        item.hint = "app_list/retry"_i18n;
        item.pick = [this, id] { install(id); };
    } else if (download) {
        item.row.value = "downloads/short/paused"_i18n;
        item.hint = "downloads/action/resume"_i18n;
        item.pick = service(&DownloadService::resume, id);
    } else if (program != programs.end()) {
        item.row.value = updateWaiting(id) ? "emu/update_available"_i18n : "ports/installed"_i18n;
        item.hint = "home/open"_i18n;
        item.pick = [this, id, path = program->second] {
            if (onCard(ports::kCard + ("/" + path))) {
                openProgram(path);
                return;
            }
            programs.erase(id); // deleted since: it can be installed again
            fill();
        };
    } else if (package) {
        item.row.value = emuSizeText(package->download);
        item.hint = "ports/install"_i18n;
        item.pick = [this, id] { install(id); };
    } else if (state == Catalog::Ready) {
        item.row.value = "ports/unavailable"_i18n;
        item.row.off = true;
    } else {
        item.row.off = true;
    }

    item.info = [this, &port, id, note] {
        RoomInfo info;
        const std::string image = ports::imagePath(id);
        if (onCard(image))
            info.cover = image;
        else
            info.placeholder = port.title;
        const auto record = installed.find(id);
        const ports::Package* package = packageOf(id);
        const std::string version = record != installed.end() ? record->second.version
                                    : package                 ? package->version
                                                              : "";
        info.facts = version + (version.empty() || !*port.license ? "" : "  ·  ") + port.license;
        if (!note.empty())
            info.text = note + "\n";
        if (package && !package->about.empty())
            info.text += package->about + "\n";
        if (!port.game) {
            info.text += "ports/ready"_i18n;
        } else {
            const std::string folder = std::string("sdmc:/") + port.folder;
            info.text += brls::getStr("ports/needs", port.game) + "\n" +
                         (*port.files ? brls::getStr("ports/files", port.files, folder)
                                      : brls::getStr("ports/all_files", folder));
        }
        return info;
    };
    return item;
}

void PortsView::fill() {
    shown = DownloadService::instance().overview();
    std::vector<RoomItem> rows;
    if (state != Catalog::Ready) {
        const bool loading = state == Catalog::Loading;
        RoomItem item;
        item.key = "catalog";
        item.row.title = loading ? "ports/loading"_i18n : "app_list/retry"_i18n;
        item.row.off = loading;
        if (!loading) {
            item.hint = "app_list/retry"_i18n;
            item.pick = [this] { loadCatalog(); };
        }
        item.info = [loading] {
            RoomInfo info;
            info.text = loading ? "" : "ports/offline"_i18n;
            return info;
        };
        rows.push_back(std::move(item));
    }

    const std::string wanted = emu::foldForSearch(query);
    std::vector<const ports::Port*> found;
    for (const ports::Port& port : ports::all())
        if (emu::foldForSearch(port.title).find(wanted) != std::string::npos)
            found.push_back(&port);
    // On the card first, then the most downloaded.
    const auto rank = [this](const ports::Port* port) {
        const ports::Package* package = packageOf(port->id);
        return std::make_pair(programs.count(port->id), package ? package->downloads : 0);
    };
    std::stable_sort(found.begin(), found.end(),
                     [&rank](const ports::Port* a, const ports::Port* b) { return rank(a) > rank(b); });
    for (const ports::Port* port : found)
        rows.push_back(itemOf(*port));
    top = "Homebrew App Store  ·  " +
          (query.empty()   ? brls::getStr("library/list/count_many", found.size())
           : found.empty() ? brls::getStr("library/list/none", query)
                           : "“" + query + "”  ·  " +
                                 brls::getStr("library/list/count_filtered", found.size(), ports::all().size()));
    setItems(std::move(rows));
    onMove();
}

// MARK: - What can be done

void PortsView::install(const std::string& id) {
    const ports::Package* package = packageOf(id);
    if (!package)
        return;
    DownloadService& service = DownloadService::instance();
    // A failed one may be of an older version.
    service.cancel(emu::portId(id));
    failures.erase(id);
    service.submit(emu::portTask(*package));
    refresher.now();
}

void PortsView::remove(const ports::Port& port) {
    const std::string id = port.id;
    auto* confirm = new Dialog(brls::getStr("ports/remove_message", port.title));
    confirm->addButton("common/cancel"_i18n, [] {});
    confirm->addButton("ports/remove"_i18n, [this, id] {
        removing.insert(id);
        fill();
        std::shared_ptr<bool> token = alive;
        brls::async([this, token, id] {
            const bool ok = ports::remove(id);
            brls::sync([this, token, id, ok] {
                if (!*token)
                    return;
                removing.erase(id);
                if (ok) {
                    installed.erase(id);
                    programs.erase(id);
                } else {
                    showError("ports/remove_failed"_i18n);
                }
                fill();
            });
        });
    });
    confirm->open();
}

void PortsView::openOptions() {
    const ports::Port* port = ports::find(selected());
    if (!port)
        return;
    std::vector<OptionsSheet::Item> items;
    if (playable(port->id))
        items.push_back({"forwarder/make"_i18n,
                         [port, program = programs[port->id]] { makeShortcut(shortcutTo(*port, program)); }});
    if (changeable(port->id)) {
        if (updateWaiting(port->id))
            items.push_back({brls::getStr("ports/update", packageOf(port->id)->version),
                             [this, port] { install(port->id); }});
        items.push_back({"ports/remove"_i18n, [this, port] { remove(*port); }});
    }
    OptionsSheet::open(port->title, std::move(items));
}

#endif // EQX_EMU_UI
