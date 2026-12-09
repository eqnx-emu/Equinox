//
//  seeding.cpp
//  Equinox
//

#include "seeding.hpp"

#include "Settings.hpp"

#include <borealis.hpp>

#include <memory>
#include <utility>

using namespace brls::literals;

namespace seeding {

void apply() {
    Settings& s = Settings::instance();
    TorrentService& service = TorrentService::instance();
    // Nothing is shared before the notice is answered: torrents kept from an
    // earlier run start without passing through the download sheet.
    service.setLiveSeeding(s.live_seeding() && s.seeding_notice_ack());
    service.setListenPort(static_cast<uint16_t>(s.listen_port()));
    service.setSeedCacheLimit(cacheBytes(s.seed_cache_mb()));
}

Sharing sharingOf(const TorrentStatus& torrent) {
    Sharing sharing;
    sharing.on = torrent.seeding && torrent.state == TorrentState::Done;
    sharing.upBps = torrent.uploadBps;
    sharing.sentBytes = torrent.uploadedBytes;
    return sharing;
}

void beforeTorrent(std::function<void()> go) {
    Settings& s = Settings::instance();
    if (!s.live_seeding() || s.seeding_notice_ack()) {
        go();
        return;
    }
    auto next = std::make_shared<std::function<void()>>(std::move(go));
    auto* dialog = new brls::Dialog("torrents/seeding/notice"_i18n);
    dialog->addButton("torrents/seeding/turn_off"_i18n, [next] {
        Settings& s = Settings::instance();
        s.set_live_seeding(false);
        s.set_seeding_notice_ack(true);
        s.save();
        apply();
        (*next)();
    });
    dialog->addButton("torrents/seeding/understood"_i18n, [next] {
        Settings& s = Settings::instance();
        s.set_seeding_notice_ack(true);
        s.save();
        apply();
        (*next)();
    });
    dialog->open();
}

}  // namespace seeding
