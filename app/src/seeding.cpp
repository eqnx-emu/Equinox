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
    // Nothing is shared before the notice is answered: torrents kept from an
    // earlier run start without passing through the download sheet.
    const bool share = s.live_seeding() && s.seeding_notice_ack();
    // The engine's side comes with the seeding of the torrent engine; until
    // then the choices are kept and shown, and nothing is shared.
    // TorrentService::instance().setLiveSeeding(share);
    (void)share;
    // TorrentService::instance().setListenPort((uint16_t)s.listen_port());
    // TorrentService::instance().setSeedCacheLimit(cacheBytes(s.seed_cache_mb()));
    (void)s;
}

Sharing sharingOf(const TorrentStatus& torrent) {
    (void)torrent;
    return {};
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
