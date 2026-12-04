//
//  ports_view.cpp
//  Equinox
//

#include "ports_view.hpp"

#if defined(EQX_EMU_UI)

#include "HttpDownload.hpp"
#include "download_service.hpp"
#include "emu/PathUtf8.hpp"
#include "emulators.hpp"
#include "helper.hpp"
#include "options_sheet.hpp"

#if defined(PLATFORM_SWITCH)
#include <switch.h>
#endif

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
    DownloadService::instance().suspend([path] {
        if (R_FAILED(envSetNextLoad(path.c_str(), ("\"" + path + "\"").c_str()))) {
            DownloadService::instance().resumeAll();
            showError("emu/cannot_launch"_i18n);
            return;
        }
        romfsExit();
        Application::quit();
    });
#else
    Application::notify(program);
#endif
}

std::string whyFailed(emu::DlResult result) {
    return result == emu::DlResult::Transient ? "emu/error_network"_i18n : "ports/bad_package"_i18n;
}
} // namespace

PortsView::PortsView() : refresher([this] { fill(); }) {
    for (const ports::Port& port : ports::all())
        if (auto record = ports::installed(port.id))
            installed[port.id] = std::move(*record);
    token = DownloadService::instance().subscribe([this](const DlEvent& event) {
        const std::string prefix = emu::portId("");
        if (event.id.rfind(prefix, 0) != 0)
            return;
        const std::string id = event.id.substr(prefix.size());
        if (event.state == emu::DlState::Failed)
            failures[id] = event.result;
        if (event.state == emu::DlState::Done && event.result == emu::DlResult::Done)
            if (auto record = ports::installed(id))
                installed[id] = std::move(*record);
    });
    registerAction("hosts/options"_i18n, BUTTON_X, [this](View*) {
        openOptions();
        return true;
    });
    onMove = [this] { setActionAvailable(BUTTON_X, changeable(selected())); };
    onSettled = [this] { loadImage(); };
    refresher.now();
    loadCatalog();
}

PortsView::~PortsView() { DownloadService::instance().unsubscribe(token); }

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
        brls::sync([this, token, found = std::move(found)] {
            if (!*token)
                return;
            packages = found;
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

std::string PortsView::programOf(const std::string& id) const {
    const auto record = installed.find(id);
    const ports::Package* package = packageOf(id);
    // Without a record the player put it there: it opens, and stays theirs.
    const std::string program = record != installed.end() ? record->second.program : package ? package->program : "";
    return !program.empty() && onCard(ports::kCard + ("/" + program)) ? program : "";
}

RoomItem PortsView::itemOf(const ports::Port& port) {
    const std::string id = port.id, program = programOf(id);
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
    } else if (!program.empty()) {
        item.row.value = updateWaiting(id) ? "emu/update_available"_i18n : "ports/installed"_i18n;
        item.hint = "home/open"_i18n;
        item.pick = [program] { openProgram(program); };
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
        info.facts = (version.empty() ? "" : version + "  ·  ") + port.license;
        if (!note.empty())
            info.text = note + "\n";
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
    top = "Homebrew App Store";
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
    for (const ports::Port& port : ports::all())
        rows.push_back(itemOf(port));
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
                if (ok)
                    installed.erase(id);
                else
                    showError("ports/remove_failed"_i18n);
                fill();
            });
        });
    });
    confirm->open();
}

void PortsView::openOptions() {
    const ports::Port* port = ports::find(selected());
    if (!port || !changeable(port->id))
        return;
    std::vector<OptionsSheet::Item> items;
    if (updateWaiting(port->id))
        items.push_back({brls::getStr("ports/update", packageOf(port->id)->version),
                         [this, port] { install(port->id); }});
    items.push_back({"ports/remove"_i18n, [this, port] { remove(*port); }});
    OptionsSheet::open(port->title, std::move(items));
}

#endif // EQX_EMU_UI
