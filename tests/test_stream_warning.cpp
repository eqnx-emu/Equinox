// Whether opening a stream warns that transfers will be paused, and of what.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "StreamWarning.hpp"

namespace {

using streamwarn::Warning;

TorrentStatus torrent(TorrentState state) {
    TorrentStatus status;
    status.state = state;
    return status;
}

InstallStatus install(InstallState state) {
    InstallStatus status;
    status.state = state;
    return status;
}

emu::DlGroup group(emu::DlKind kind, size_t running, size_t queued = 0, size_t paused = 0, size_t failed = 0) {
    emu::DlGroup g;
    g.kind = kind;
    g.running = running;
    g.queued = queued;
    g.paused = paused;
    g.failed = failed;
    return g;
}

Warning warn(const std::vector<emu::DlGroup>& groups, const std::vector<TorrentStatus>& torrents,
             const std::vector<InstallStatus>& installs, bool enabled = true) {
    emu::DlOverview overview;
    overview.groups = groups;
    return streamwarn::warningFor(streamwarn::activeTransfers(overview, torrents, installs), enabled);
}

}  // namespace

TEST_CASE("nothing running: the stream opens without a word") {
    CHECK(warn({}, {}, {}) == Warning::None);
    // Waiting, paused, finished, failed, or waiting for the choice of files.
    CHECK(warn({group(emu::DlKind::Runner, 0, 1), group(emu::DlKind::Port, 0, 0, 1),
                group(emu::DlKind::AppUpdate, 0, 0, 0, 1)},
               {torrent(TorrentState::Queued), torrent(TorrentState::Paused), torrent(TorrentState::Done),
                torrent(TorrentState::Failed), torrent(TorrentState::Choosing)},
               {install(InstallState::Done), install(InstallState::Failed), install(InstallState::Interrupted)}) ==
          Warning::None);
    // Covers and game data are paused silently, however many run.
    CHECK(warn({group(emu::DlKind::Cover, 1, 400), group(emu::DlKind::GameData, 1, 30),
                group(emu::DlKind::Media, 1)},
               {}, {}) == Warning::None);
}

TEST_CASE("a download running: said, with how many") {
    for (TorrentState state : {TorrentState::Running, TorrentState::Verifying, TorrentState::FetchingInfo})
        CHECK(warn({}, {torrent(state)}, {}) == Warning::Downloads);
    for (emu::DlKind kind : {emu::DlKind::Runner, emu::DlKind::Port, emu::DlKind::AppUpdate})
        CHECK(warn({group(kind, 1)}, {}, {}) == Warning::Downloads);

    emu::DlOverview overview;
    overview.groups = {group(emu::DlKind::Runner, 1), group(emu::DlKind::Cover, 1, 9), group(emu::DlKind::Port, 0, 1)};
    const streamwarn::Active active = streamwarn::activeTransfers(
        overview, {torrent(TorrentState::Running), torrent(TorrentState::Queued), torrent(TorrentState::FetchingInfo)},
        {});
    CHECK(active.downloads == 3);
    CHECK(!active.install);
}

TEST_CASE("an installation running, alone or with downloads") {
    CHECK(warn({}, {torrent(TorrentState::Done)}, {install(InstallState::Running)}) == Warning::Install);
    CHECK(warn({}, {}, {install(InstallState::Queued)}) == Warning::Install);
    CHECK(warn({}, {torrent(TorrentState::Running), torrent(TorrentState::Done)}, {install(InstallState::Running)}) ==
          Warning::Both);
    CHECK(warn({group(emu::DlKind::AppUpdate, 1)}, {}, {install(InstallState::Running)}) == Warning::Both);
}

TEST_CASE("the warning turned off: never, whatever runs") {
    CHECK(warn({group(emu::DlKind::Runner, 1)}, {torrent(TorrentState::Running)}, {install(InstallState::Running)},
               false) == Warning::None);
    CHECK(warn({}, {}, {}, false) == Warning::None);
}
