//
//  transfers.cpp
//  Equinox
//

#include "transfers.hpp"

#include "download_service.hpp"
#include "torrent_service.hpp"

#include <memory>

namespace transfers {

void suspend(std::function<void()> stopped) {
    // Both callbacks run on the UI thread, so the count needs no lock.
    auto left = std::make_shared<int>(2);
    auto one = [left, stopped = std::move(stopped)] {
        if (--*left == 0 && stopped) stopped();
    };
    DownloadService::instance().suspend(one);
    TorrentService::instance().suspend(one);
}

void resumeAll() {
    DownloadService::instance().resumeAll();
    TorrentService::instance().resumeAll();
}

bool suspended() {
    return DownloadService::instance().suspended() || TorrentService::instance().suspended();
}

}  // namespace transfers
