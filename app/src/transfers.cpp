//
//  transfers.cpp
//  Equinox
//

#include "transfers.hpp"

#include "Settings.hpp"
#include "StreamWarning.hpp"
#include "LibrarySources.hpp"
#include "download_service.hpp"
#include "install_service.hpp"
#include "pc_saves_service.hpp"
#include "torrent_service.hpp"
#include "web_manager.hpp"

#include <borealis.hpp>

#include <memory>

namespace transfers {

void suspend(std::function<void()> stopped) {
    // Both callbacks run on the UI thread, so the count needs no lock.
    auto left = std::make_shared<int>(5);
    auto one = [left, stopped = std::move(stopped)] {
        if (--*left == 0 && stopped) stopped();
    };
    DownloadService::instance().suspend(one);
    TorrentService::instance().suspend(one);
    InstallService::instance().suspend(one);
    webmgr::suspend(one);
    PcSavesService::instance().suspend(one);
    // The trackers of the library page are not asked meanwhile: nothing to wait for.
    library::SourceFinder::instance().suspend();
}

void resumeAll() {
    DownloadService::instance().resumeAll();
    TorrentService::instance().resumeAll();
    InstallService::instance().resumeAll();
    webmgr::resumeAll();
    PcSavesService::instance().resumeAll();
    library::SourceFinder::instance().resume();
}

bool suspended() {
    return DownloadService::instance().suspended() || TorrentService::instance().suspended() ||
           InstallService::instance().suspended() ||
           PcSavesService::instance().suspended();
}

void warnThen(const std::string& words, std::function<void()> go) {
    const streamwarn::Active active =
        streamwarn::activeTransfers(DownloadService::instance().overview(), TorrentService::instance().snapshot(),
                                    InstallService::instance().snapshot());
    const bool one = active.downloads == 1;
    std::string warning;
    switch (streamwarn::warningFor(active, Settings::instance().warn_stream_pause())) {
    case streamwarn::Warning::None:
        go();
        return;
    case streamwarn::Warning::Downloads:
        warning = one ? brls::getStr(words + "/download_one") : brls::getStr(words + "/downloads", active.downloads);
        break;
    case streamwarn::Warning::Install:
        warning = brls::getStr(words + "/install");
        break;
    case streamwarn::Warning::Both:
        warning = one ? brls::getStr(words + "/both_one") : brls::getStr(words + "/both", active.downloads);
        break;
    }
    // Going on is the first button: the one that has the focus.
    auto* dialog = new brls::Dialog(warning);
    dialog->addButton(brls::getStr("streaming/pause_warning/continue"), go);
    dialog->addButton(brls::getStr("streaming/pause_warning/never"), [go] {
        Settings::instance().set_warn_stream_pause(false);
        Settings::instance().save();
        go();
    });
    dialog->addButton(brls::getStr("common/cancel"), [] {});
    dialog->open();
}

}  // namespace transfers
