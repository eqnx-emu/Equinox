/*
 * Equinox. Fetches the info dictionary of a magnet link from peers: the
 * extension protocol (BEP 10) and ut_metadata (BEP 9). Peers come from the
 * trackers of the link and from its x.pe addresses only: no DHT, no peer
 * exchange. The flow follows the magnet resolver of PiPEnx
 * (https://github.com/i3sey/pipensx, commit 5f1bcae, GPL-3.0,
 * src/app/magnet_resolver.cpp); the code is Equinox's, without its DHT, PEX,
 * MSE and parallel workers.
 */
#pragma once

#include "magnet.h"
#include "tracker.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An info dictionary larger than this is refused: the cap of a .torrent. */
#define METADATA_MAX_SIZE (4 * 1024 * 1024)

typedef enum {
    METADATA_OK = 0,
    METADATA_CANCELLED,
    METADATA_NO_PEERS,  /* the deadline came and no source gave a peer */
    METADATA_NO_ANSWER, /* there were peers; none gave the right metadata in time */
    METADATA_NO_MEMORY,
} metadata_result_t;

typedef struct {
    uint32_t peers_found;
    uint32_t peers_connected;   /* past the BitTorrent handshake */
    uint32_t peers_no_metadata; /* no extension protocol, or no ut_metadata */
    uint32_t hash_mismatches;   /* sent a dictionary of another hash */
    tracker_scrape_t swarm;     /* what the trackers' announces said of the swarm */
    uint32_t tracker_peers;     /* the peers the trackers gave, each once, not known before */
} metadata_stats_t;

/* Polled at least every 100 ms: non-zero gives up. */
typedef int (*metadata_cancel_cb)(void *user);

/*
 * Blocking; any thread, no shared state. On METADATA_OK *torrent is a
 * malloc'ed .torrent file: the trackers of the link and the info dictionary,
 * whose SHA-1 is the hash of the link. stats may be NULL.
 */
metadata_result_t metadata_fetch(const magnet_t *magnet, const uint8_t peer_id[20],
                                 uint32_t timeout_ms, metadata_cancel_cb cancel,
                                 void *cancel_user, uint8_t **torrent,
                                 size_t *torrent_len, metadata_stats_t *stats);

/* The .torrent a magnet link and its info dictionary make. NULL without memory. */
uint8_t *metadata_build_torrent(const magnet_t *magnet, const uint8_t *info,
                                size_t info_len, size_t *torrent_len);

#ifdef __cplusplus
}
#endif
