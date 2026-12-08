/*
 * BitTorrent engine, ported from PiPEnx (https://github.com/i3sey/pipensx,
 * commit 5f1bcae, GPL-3.0). See torrent.c for what was cut.
 *
 * Single-owner: every function here must be called from the one thread that
 * owns the torrent_t. There is no lock inside.
 */
#pragma once
#include "metainfo.h"
#include "piece.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct torrent torrent_t;

typedef struct {
    const storage_file_config_t *files; /* metainfo.num_files entries */
    int strict_piece_order;
    const uint32_t *piece_order;
    uint32_t piece_order_count;
    int (*request_allowed)(void *user, uint32_t piece);
    void *request_allowed_user;
    uint32_t strict_order_lookahead; /* 0 = default */
    uint32_t request_pipeline_limit; /* per peer, 0 = MAX_PIPELINE */
    uint32_t hedge_after_ms; /* duplicate critical requests after this age */
    int strict_fill_pending_first;
    uint32_t max_inflight_pieces; /* 0 = unlimited (no piece-buffer RAM cap) */
    const char *telemetry_tag; /* copied by torrent_create_ex */
    /*
     * Fast resume: have-bitfield saved by torrent_copy_have_bitfield at a
     * previous orderly teardown. Used only when have_bitfield_len equals
     * (num_pieces+7)/8; copied during create, need not outlive the call.
     * Skips the startup hash scan entirely; the final verification pass at
     * completion still re-hashes everything, so a wrong bitfield self-heals.
     * Live downloads (an all-zero bitfield) skip that pass: pieces were
     * already hashed in RAM.
     */
    const uint8_t *have_bitfield;
    uint32_t have_bitfield_len;
    /* Peers connected at once, dialed or accepted: 0 or above MAX_PEERS is
       MAX_PEERS (peer.h). */
    uint32_t max_peers;
} torrent_options_t;

typedef struct {
    uint32_t num_pieces_done;
    uint32_t num_pieces;
    uint32_t num_peers;        /* occupied peer slots, incl. connecting */
    uint32_t num_active_peers; /* peers past handshake (PS_ACTIVE) */
    uint64_t downloaded;  /* bytes received during this session */
    uint64_t completed_bytes;
    uint64_t total_bytes;
    uint64_t skipped_bytes;
    uint64_t speed_bps;   /* bytes/sec, updated ~1/sec */
    uint64_t last_payload_ms; /* monotonic time of last accepted payload */
    uint32_t num_pieces_verified;
    int      verifying;   /* startup or final verification is in progress */
    int      complete;    /* 1 when all pieces verified */
    uint64_t uploaded;    /* payload bytes sent during this session */
    uint64_t upload_bps;  /* updated ~1/sec */
    uint64_t seed_cache_bytes;
    uint32_t available_pieces; /* we can upload, counted ~1/sec */
} torrent_stat_t;

/*
 * Create torrent engine and dispatch the first tracker announce.
 * listen_port: TCP port advertised to the swarm and bound for incoming
 * peers (0 = ephemeral).
 * outdir: where to write downloaded files.
 * mi and outdir are borrowed: both must outlive the torrent.
 */
torrent_t *torrent_create(const metainfo_t *mi,
                          uint16_t listen_port,
                          const char *outdir);
torrent_t *torrent_create_ex(const metainfo_t *mi,
                             uint16_t listen_port,
                             const char *outdir,
                             const torrent_options_t *options);
/* Joins the hash thread and closes every socket and file. The announce thread
   gets 2 s to end; one that is still inside the resolver or a tracker after
   that keeps running on data of its own and is joined by
   torrent_reap_announces. */
void        torrent_destroy(torrent_t *t);

/* Joins the announce threads that outlived their torrent. wait 0: only those
   that already ended. wait 1: tells the others to give up and blocks until
   each one has ended (bounded by the resolver and one tracker timeout).
   Call with 1 before the process exits: no thread may be left. Any thread. */
void        torrent_reap_announces(int wait);

/*
 * Run one tick of the event loop (blocks in poll for at most ~10 ms).
 * Returns 0 when the download is complete, 1 to keep going, -1 on a fatal
 * error (see torrent_last_error).
 */
int  torrent_tick(torrent_t *t);

/*
 * Snapshot the have-bitfield for fast-resume persistence. Flushes any
 * in-flight background piece verification first, so a verified piece is never
 * dropped at pause/teardown, then fflush()es disk storage.
 * Returns the required byte count when out is NULL, the bytes copied
 * otherwise. Returns 0 while startup verification is still running — the
 * bitfield is incomplete then and MUST NOT be persisted (arming it would
 * skip the scan that reclaims unscanned-but-valid pieces on disk).
 */
uint32_t torrent_copy_have_bitfield(torrent_t *t, uint8_t *out,
                                    uint32_t out_len);

void torrent_stat(const torrent_t *t, torrent_stat_t *s);
const char *torrent_last_error(const torrent_t *t);
/* The fatal error is a full disk: worth trying again once there is room. */
int torrent_disk_full(const torrent_t *t);
/* A peer known without a tracker (x.pe of a magnet link): queued to be dialed
   unless it is connected, queued or blocked already. ip and port in network
   order. Returns 1 when queued. */
int torrent_add_peer(torrent_t *t, uint32_t ip, uint16_t port);
/* An address the engine dials: not unspecified, loopback, link-local or
   multicast. Network order. Any thread. */
int torrent_peer_allowed(uint32_t ip, uint16_t port);

/* Uploading, off by default: interested peers are unchoked, 4 at a time.
   Off also drops the seed cache. */
void torrent_set_upload_enabled(torrent_t *t, int enabled);
/* RAM kept for verified pieces that are not on the card (SINK files), so
   they can be uploaded: up to `bytes`, whole pieces. Only shrinks once set;
   0 frees it. */
void torrent_set_seed_cache_limit(torrent_t *t, uint64_t bytes);
/* Stops downloading for good and uploads what it has: torrent_tick returns
   1 from then on, never 0. */
void torrent_enter_upload_only(torrent_t *t);
/* The port it listens on for peers, 0 when it does not. */
uint16_t torrent_listen_port(const torrent_t *t);
/* For the resume from a console sleep, at the next tick: closes every peer
   and queues it again without a block, lifts the blocks set around the
   sleep, opens the TCP and uTP sockets again on the same ports and asks the
   tracker at once. Pieces and queue stay. Any thread; returns at once. The
   engine also does it by itself after a tick gap of 10 s, and when peers
   are queued and none connected for 60 s; a socket error that means the
   socket is gone only opens that socket again. */
void torrent_network_reset(torrent_t *t);

/* Test hook: accept peers on 127.0.0.0/8. */
void torrent_debug_loopback_peers(int on);
/* Test hook: how long a peer that failed is blocked; 0 puts 60 s back. */
void torrent_debug_blocklist_ms(uint32_t ms);
/* Test hook: the last tick was `ms` earlier, as after a console sleep. */
void torrent_debug_tick_gap(torrent_t *t, uint32_t ms);
/* Test hook: closes the listening sockets under the engine. */
void torrent_debug_break_sockets(torrent_t *t);
/* Test hook: queued and none connected this long resets; 0 puts 60 s back. */
void torrent_debug_no_peers_reset_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif
