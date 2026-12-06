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
uint32_t tracker_announce_stats(const metainfo_t *mi, const uint8_t *peer_id,
    uint16_t listen_port, int64_t downloaded, int64_t left, int64_t uploaded,
    uint8_t *compact_out, uint32_t max_peers, int event,
    tracker_cancel_cb cancel, void *cancel_user);

/* Test hook: every announce first blocks for ms, deaf to cancel, the way a
   resolver that does not return would. 0 turns it off. */
void tracker_debug_stall_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif
