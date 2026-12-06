// Manual check, not a test: downloads one single-file torrent through
// TorrentService on the host.  torrent_fetch <file.torrent> <dest dir>
#include "torrent/core/util.h"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <file.torrent> <dest dir>\n", argv[0]);
        return 2;
    }
    TorrentService& service = TorrentService::instance();
    service.start();
    if (argc > 3) log_set_sink([](const char* line) { fprintf(stderr, "%s\n", line); });
    if (!service.submitTorrentFile(argv[1], argv[2])) {
        fprintf(stderr, "rejected\n");
        service.shutdown();
        return 1;
    }
    static const char* names[] = {"queued", "verifying", "running", "paused", "failed", "done"};
    TorrentStatus status;
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        brls::runSync();
        status = service.snapshot();
        const bool ended =
            status.state == TorrentState::Done || status.state == TorrentState::Failed;
        if (ended || std::chrono::steady_clock::now() >= next) {
            next = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            printf("%s %s %llu/%llu bytes, %u/%u pieces, %llu KiB/s, %u peers %s\n",
                   names[static_cast<int>(status.state)], status.name.c_str(),
                   static_cast<unsigned long long>(status.bytesDone),
                   static_cast<unsigned long long>(status.bytesTotal), status.piecesDone,
                   status.piecesTotal, static_cast<unsigned long long>(status.downBps / 1024),
                   status.peers, status.error.c_str());
            fflush(stdout);
        }
        if (ended) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    service.shutdown();
    return status.state == TorrentState::Done ? 0 : 1;
}
