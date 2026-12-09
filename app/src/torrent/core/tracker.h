/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0).
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "metainfo.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*tracker_cancel_cb)(void *user);

/* BEP-15 event codes, also used as HTTP `event=` (none sends no event). */
#define TRACKER_EVENT_NONE      0
#define TRACKER_EVENT_COMPLETED 1
#define TRACKER_EVENT_STARTED   2
#define TRACKER_EVENT_STOPPED   3
#define TRACKER_EVENT_PAUSED    4

/*
 * Announce to every tracker of the torrent and collect a compact peer list.
 * Blocking (each tracker has its own timeout), so call it off the torrent
 * thread. Returns the number of peers; fills compact_out (6 bytes each:
 * ip+port BE). max_peers = entries that fit in compact_out.
 *
 * cancel is polled before each tracker and during each transfer, so a
 * teardown does not have to wait out every tracker in the list. May be NULL.
 */
struct tracker_scrape_s;
uint32_t tracker_announce_stats(const metainfo_t *mi, const uint8_t *peer_id,
    uint16_t listen_port, int64_t downloaded, int64_t left, int64_t uploaded,
    uint8_t *compact_out, uint32_t max_peers, int event,
    tracker_cancel_cb cancel, void *cancel_user, struct tracker_scrape_s *swarm);

/* Equinox. The scrape of one tracker: how many seed, fetch and finished each
   torrent of `hashes`, asked in one request (BEP 48 over HTTP, BEP 15 action 2
   over UDP). Blocking, for up to about timeout_ms plus the name lookup. 1 when
   the tracker answered: out[i].found says whether it knew hashes[i]. 0 when it
   has no scrape, refused, or did not answer in time; out is all zero then. */
#define TRACKER_SCRAPE_MAX 70  /* hashes in one request: 1416 bytes over UDP */

/* Also what an announce says of the swarm (tracker_announce_stats' `swarm`,
   may be NULL): the most any tracker said, found when one said it, answered
   when one answered at all. */
typedef struct tracker_scrape_s {
    int32_t seeders;    /* complete */
    int32_t leechers;   /* incomplete */
    int32_t downloads;  /* downloaded */
    int     found;
    int     answered;  /* announce only */
    int32_t interval;  /* announce only: the longest any tracker asked for, s; 0 none */
} tracker_scrape_t;

int tracker_scrape(const char *url, const uint8_t (*hashes)[20], size_t count,
                   tracker_scrape_t *out, int timeout_ms,
                   tracker_cancel_cb cancel, void *cancel_user);

/* BEP 48: the scrape address of an HTTP announce, its last path part
   "announce..." made "scrape...". 0 when it has none: no scrape there. */
int tracker_scrape_url(const char *announce, char *out, size_t outsz);

/* The answers, apart for the tests. HTTP: the bencoded body, its "files"
   dictionary by raw hash. UDP: the datagram, its rows in the order asked. */
int tracker_parse_http_scrape(const char *body, size_t len, const uint8_t (*hashes)[20],
                              size_t count, tracker_scrape_t *out);
int tracker_parse_udp_scrape(const uint8_t *resp, size_t len, uint32_t txid, size_t count,
                             tracker_scrape_t *out);

/* Test hook: every announce first blocks for ms, deaf to cancel, the way a
   resolver that does not return would. 0 turns it off. */
void tracker_debug_stall_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif
