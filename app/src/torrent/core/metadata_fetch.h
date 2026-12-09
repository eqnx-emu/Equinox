/*
 * Equinox. Fetches the info dictionary of a magnet link from peers: the
 * extension protocol (BEP 10) and ut_metadata (BEP 9). Peers come from the
 * trackers of the link, from its x.pe addresses and from the DHT (dht.h, a
 * lookup without announce); no peer exchange. The flow follows the magnet
 * resolver of PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0, src/app/magnet_resolver.cpp); the code is Equinox's, without its
 * PEX and MSE.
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
/* Peers asked at once, at most. */
#define METADATA_MAX_SLOTS 8

typedef enum {
    METADATA_OK = 0,
    METADATA_CANCELLED,
    METADATA_NO_PEERS,  /* the deadline came and no source gave a peer */
    METADATA_NO_ANSWER, /* there were peers; none gave the right metadata in time */
    METADATA_NO_MEMORY,
} metadata_result_t;

typedef struct {
    uint32_t peers_found;
    uint32_t peers_tried;       /* a connection was tried */
    uint32_t peers_connected;   /* past the BitTorrent handshake */
    uint32_t peers_ut_metadata; /* said they give it (ut_metadata and its size) */
    uint32_t peers_no_metadata; /* no extension protocol, or no ut_metadata */
    uint32_t hash_mismatches;   /* sent a dictionary of another hash */
    tracker_scrape_t swarm;     /* what the trackers' announces said of the swarm */
    uint32_t tracker_peers;     /* the peers the trackers gave, each once, not known before */
    uint32_t dht_peers;         /* the peers the DHT gave, each once, not known before */
    uint32_t first_block_ms;    /* from the start to the first block of it; 0: none came */
    uint32_t took_ms;
} metadata_stats_t;

/* Polled at least every 100 ms: non-zero gives up. */
typedef int (*metadata_cancel_cb)(void *user);

/*
 * Blocking; any thread, no shared state. Up to `slots` peers are asked at
 * once (0 or past METADATA_MAX_SLOTS: METADATA_MAX_SLOTS); the first whose
 * dictionary has the link's hash wins and the others are closed. On
 * METADATA_OK *torrent is a malloc'ed .torrent file: the trackers of the link
 * and the info dictionary. stats may be NULL.
 */
metadata_result_t metadata_fetch(const magnet_t *magnet, const uint8_t peer_id[20],
                                 uint32_t timeout_ms, uint32_t slots, metadata_cancel_cb cancel,
                                 void *cancel_user, uint8_t **torrent,
                                 size_t *torrent_len, metadata_stats_t *stats);

/* The .torrent a magnet link and its info dictionary make. NULL without memory. */
uint8_t *metadata_build_torrent(const magnet_t *magnet, const uint8_t *info,
                                size_t info_len, size_t *torrent_len);

#ifdef __cplusplus
}
#endif
