// Manual check, not a test: downloads a real torrent through TorrentService
// on the host.
//   torrent_fetch <file.torrent> <dest dir> [files, e.g. 0,2 | all] [seconds] [v]
// The queue is kept in <dest dir>/.state, so a second run goes on where the
// first stopped. With `seconds` it leaves after that long, as an app restart.
#include "torrent/core/util.h"
#include "torrent_service.hpp"

#include <borealis.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <file.torrent> <dest dir> [files|all] [seconds] [v]\n", argv[0]);
        return 2;
    }
    const std::string dest = argv[2];
    std::vector<uint32_t> files;
    if (argc > 3 && std::string(argv[3]) != "all") {
        for (const char* p = argv[3]; *p;) {
            char* end = nullptr;
            files.push_back(static_cast<uint32_t>(strtoul(p, &end, 10)));
            p = *end ? end + 1 : end;
        }
    }
    const int seconds = argc > 4 ? atoi(argv[4]) : 0;

    TorrentInfo info;
    if (TorrentService::inspect(argv[1], info) != TorrentRefusal::None) {
        fprintf(stderr, "not a usable torrent\n");
        return 1;
    }
    for (size_t i = 0; i < info.files.size(); i++)
        printf("file %zu: %s (%llu bytes)\n", i, info.files[i].path.c_str(),
               static_cast<unsigned long long>(info.files[i].size));

    TorrentService& service = TorrentService::instance();
    service.start(dest + "/.state");
    if (argc > 5) log_set_sink([](const char* line) { fprintf(stderr, "%s\n", line); });
    const TorrentRefusal refusal = service.submitTorrentFile(argv[1], dest, files);
    if (refusal == TorrentRefusal::Queued) {
        printf("already in the saved queue: going on\n");
    } else if (refusal != TorrentRefusal::None) {
        fprintf(stderr, "rejected (%d)\n", static_cast<int>(refusal));
        service.shutdown();
        return 1;
    }
    static const char* names[] = {"queued", "verifying", "running", "paused", "failed", "done"};
    TorrentStatus status;
    const auto started = std::chrono::steady_clock::now();
    auto next = started;
    for (;;) {
        brls::runSync();
        for (const TorrentStatus& s : service.snapshot())
            if (s.id == info.id) status = s;
        const auto now = std::chrono::steady_clock::now();
        const bool ended = status.state == TorrentState::Done ||
                           status.state == TorrentState::Failed ||
                           status.state == TorrentState::Paused ||
                           (seconds > 0 && now - started >= std::chrono::seconds(seconds));
        if (ended || now >= next) {
            next = now + std::chrono::seconds(2);
            printf("%s %s %llu/%llu bytes, %u/%u pieces, %u/%u files, %llu KiB/s, %u peers %s\n",
                   names[static_cast<int>(status.state)], status.name.c_str(),
                   static_cast<unsigned long long>(status.bytesDone),
                   static_cast<unsigned long long>(status.bytesTotal), status.piecesDone,
                   status.piecesTotal, status.filesChosen, status.filesTotal,
                   static_cast<unsigned long long>(status.downBps / 1024), status.peers,
                   status.error.c_str());
            fflush(stdout);
        }
        if (ended) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    service.shutdown();
    return status.state == TorrentState::Done ? 0 : 1;
}
