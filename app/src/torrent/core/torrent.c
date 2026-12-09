/*
 * BitTorrent engine, ported from PiPEnx (https://github.com/i3sey/pipensx,
 * commit 5f1bcae, GPL-3.0). Cut down for Equinox: TCP peers with uTP as
 * the fallback (MSE or plain over either), HTTP/UDP trackers, PEX, incoming
 * connections and uploading. Holepunch, magnet hand-off, web seeds and UPnP
 * were removed. Equinox adds
 * the peer cap of torrent_options_t, a second chance for blocked peers and
 * a log of where each peer came from.
 */
#include "torrent.h"
#include "client_identity.h"
#include "dht.h"
#include "piece.h"
#include "tracker.h"
#include "net.h"
#include "peer.h"
#include "util.h"
#include "storage.h"
#include "seed_cache.h"
#include "utp.h"
#include <stdatomic.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <pthread.h>

#define MAX_PEER_QUEUE 1024
#define CONNECT_INTERVAL_MS 50
/* A μTP-only or firewalled peer's TCP SYN just hangs, squatting a slot until
   this fires; a reachable plaintext-TCP peer answers well inside it. Keep it
   short so the burst dialer can cycle through a big peer list quickly.
   Handshake/MSE get a longer budget: those peers already completed TCP, and
   a 1.5 s cut would drop slow-but-good Switch Wi-Fi peers into μTP. */
#define CONNECT_TIMEOUT_MS   1500
#define HANDSHAKE_TIMEOUT_MS 4000
/* Keep this many sockets mid-connect at once (PERF: dial in bursts instead of
   one peer per CONNECT_INTERVAL_MS) so the reachable TCP peers in a large
   announce are found in ~one pass rather than dribbled out over seconds.
   Equinox: 16, as PiPEnx. TCP dials also stay under the socket-pool
   ceiling (tcp_ceiling), uTP dials under UTP_DIALS_IN_FLIGHT. */
#define CONNECT_IN_FLIGHT   16
/* uTP dials hang up to UTP_CONNECT_TIMEOUT_MS: at most this many at once, so
   a queue of unreachable uTP peers cannot hold every dial slot. */
#define UTP_DIALS_IN_FLIGHT 4
/* Queue entries a dial looks through for one its transport has room for. */
#define DIAL_SCAN           64
/* After ENOBUFS, TCP sockets stay at the count that hit it (never below
   this), one more allowed every TCP_CEILING_RAISE_MS. */
#define TCP_CEILING_FLOOR    4
#define TCP_CEILING_RAISE_MS 30000ULL
/* A tick this late means the process stood still (the console slept). */
#define TICK_GAP_MS          10000ULL
/* A broken listening socket is opened again at most this often. */
#define SOCKET_REOPEN_MS     5000ULL
/* Why the network is reset (network_reset): the console woke, a tick came
   TICK_GAP_MS late, or peers were queued and none connected for
   NO_PEERS_RESET_MS. */
#define NET_RESET_RESUME     1
#define NET_RESET_GAP        2
#define NET_RESET_NO_PEERS   3
#define NET_RESET_POLL       4
#define NO_PEERS_RESET_MS    60000ULL
/* Blocks set this long before the reset (before the gap, after a sleep)
   are lifted by it: those peers failed because of the network. */
#define RESET_WINDOW_MS      60000ULL
/* Evict an ACTIVE peer that keeps us choked with no piece for this long: it is
   dead weight holding a slot a productive peer could use. 60s, not 20s:
   stock BitTorrent optimistic-unchokes every 30s, so a 20s give-up evicts
   peers just before they would unchoke us — the log showed a steady
   evict/reconnect churn (active 8-13, unchoked only 5-6) with speed
   collapsing between reconnect slow-starts. */
#define PEER_CHOKE_GIVEUP_MS 60000ULL
#define TRACKER_REANNOUNCE_MS (30*60*1000ULL)  /* 30 min */
/* When the swarm is peer-starved, don't wait the full interval — re-announce
   early to pull in a fresh peer set (PERF_PLAN 1.6). Rate-limited so we never
   hammer the tracker more than once per this window.
   Equinox: 5 min, libtorrent's min_announce_interval. Every 15 s the tracker
   answered the same 30 peers ("0 new") while 800 waited in the queue. An
   announce that brought no peer (tracker down or empty) retries after 60 s. */
#define TRACKER_STARVED_REANNOUNCE_MS  300000ULL
#define TRACKER_EMPTY_REANNOUNCE_MS     60000ULL
/* Short of peers: fewer active than this, or than a quarter of max_peers. */
#define TRACKER_STARVED_ACTIVE_PEERS  5
#define PEER_TIMEOUT_MS       60000
#define REQUEST_TIMEOUT_MS    15000
#define MAX_ACTIVE_PEERS      MAX_PEERS
/* uTP peers at once, out of the same max_peers as TCP: LEDBAT yields to other
   traffic, so a swarm of them is slow. */
#define MAX_UTP_PEERS           8
#define UTP_TIMEOUT_INTERVAL_MS 500
/* libutp sends the SYN again only after 3 s, and gives up after the third. */
#define UTP_CONNECT_TIMEOUT_MS  9500
#define TELEMETRY_INTERVAL_MS 5000
#define MIN_REQUEST_PIPELINE  8
/* Adaptive per-peer request pipeline (PERF_PLAN 5.2): size the in-flight window
   to roughly PIPELINE_TARGET_MS of the peer's measured download rate. Until a
   peer has a rate sample, assume PIPELINE_BOOTSTRAP_BPS so it can ramp. */
#define PIPELINE_TARGET_MS     2000ULL
#define PIPELINE_BOOTSTRAP_BPS (1024ULL * 1024ULL)  /* 1 MiB/s */
/* A peer that has never delivered a block gets only a shallow probe window:
   a bootstrap-rate window (128 requests) on a peer that turns out to be dead
   locks that many head-piece blocks for the whole request timeout. */
#define BOOTSTRAP_PIPELINE     16
/* Requests to a zero-delivery peer expire on a short fuse so hostage blocks
   return to the pool quickly; the full REQUEST_TIMEOUT_MS applies only once
   the peer has proven it delivers. 8s, not 4s: half this swarm is \u03bcTP
   (TCP dial fails -> fallback) and LEDBAT + Switch WiFi routinely needs
   >4s for the first block (handshake + bitfield + LEDBAT ramp), so 4s
   expired whole probe windows (256 expired per 10s in the log), slapped a
   strike + cooldown on peers that were merely slow, and the speed
   oscillated 633bps..3MB/s. */
#define FIRST_BLOCK_TIMEOUT_MS 8000
/* A peer whose requests expired but that delivered a block this recently is
   servicing its queue — release the stale blocks without a strike/cooldown,
   otherwise the cooldown starves a productive peer and its rate EMA (and
   with it the adaptive pipeline) collapses. */
#define STRIKE_GRACE_MS        2000
#define TIMEOUT_COOLDOWN_BASE_MS 2000
#define TIMEOUT_COOLDOWN_MAX_MS  10000
/* After the install gate releases (rate_freeze 1->0) the request pipelines
   are still refilling — the gate re-anchored its admission edge and the
   first 1 s rate sample would measure that refill trickle, ratcheting the
   EMA (and with it the pipeline depth) down a notch per throttle cycle.
   Samples inside this window after a lift are discarded like frozen ones
   (bugfix-guide 2026-09-28 F1: speed ratcheted to a stop over ~1 h). */
#define RATE_FREEZE_RESUME_GUARD_MS 2000
#define TIMEOUT_DISCONNECT_STRIKES 3
#define TIMEOUT_DISCONNECT_IDLE_MS (REQUEST_TIMEOUT_MS * 2)
#define MAX_HEDGES_PER_TICK   16
#define MAX_ENDGAME_HEDGES_PER_TICK 32
#define MAX_HEDGED_BLOCKS     64
#define HEDGE_INTERVAL_MS     250
/* Last 1 MiB of the head piece (64 × 16 KiB): duplicate outstanding blocks
   to every other unchoked peer instead of waiting out hedge_after_ms=5 s.
   A 16 MiB piece with 4 leftover blocks sat 8–22 s in the GTA5 log. */
#define HEDGE_ENDGAME_REMAINING 64
#define HEDGE_ENDGAME_AFTER_MS  500
#define HEDGE_ENDGAME_COPIES    4
/* Adaptive hedge threshold (PERF_PLAN 5.1): duplicate a head-window request
   once it is HEDGE_LATENCY_MULT times older than the median active-peer block
   latency, instead of waiting for the static hedge_after_ms. The static value
   stays as the upper bound; the floor keeps a noisy estimate from spraying
   duplicates. Below HEDGE_MIN_LATENCY_PEERS sampled peers the static value is
   used — with one peer there is nobody to hedge to anyway. */
#define HEDGE_LATENCY_MULT      4
#define HEDGE_ADAPTIVE_MIN_MS   500
#define HEDGE_MIN_LATENCY_PEERS 2
#define DEFAULT_HEDGE_AFTER_MS  5000
#define KEEPALIVE_INTERVAL_MS   60000
#define LISTEN_BACKLOG          16
#define MAX_PEER_TELEMETRY    8
/* One tracker announce carries ~120 peers; a 64-slot blocklist cannot hold a
   single bad announce, so dead endpoints were re-dialed every re-announce
   (840 TCP fails + 1490 handshake timeouts in one session). 256 holds two
   full announces. */
#define PEER_BLOCKLIST_SIZE   256
#define PEER_BLOCKLIST_MS     60000
/* Equinox: a tracker gives 20-30 peers an announce, so a peer that failed
   is dialed again when its block ends, up to this many times. The addresses
   queued are remembered for that, the oldest going first. */
#define KNOWN_PEERS           MAX_PEER_QUEUE
#define KNOWN_PEER_RETRIES    3
#define PEX_INTERVAL_MS       60000
#define PEX_SEND_MAX          32
/* Peers we upload to at once, and how fast in all. */
#define UPLOAD_SLOTS          4
#define UPLOAD_BYTES_PER_SEC  (1024 * 1024)
/* Upload-only: a peer that needs nothing from us goes after this. */
#define SEED_PEER_GRACE_MS    5000
#define HEALTH_INTERVAL_MS    30000
/* Startup verification runs in time-budgeted batches per tick so the tick
   still reaches poll(): sockets stay serviced and dials/handshakes proceed
   while pieces are being checked. Request scheduling stays gated until the
   check finishes, so nothing is downloaded that may already be on disk. */
#define STARTUP_VERIFY_BUDGET_MS 50
/* Equinox: how long torrent_destroy waits for the announce thread. */
#define TORRENT_ANNOUNCE_WAIT_MS 2000
#define TORRENT_ANNOUNCE_MAX_ORPHANS 4

struct peer_addr {
    uint32_t ip;   /* network byte order */
    uint16_t port; /* network byte order */
    uint8_t  no_mse; /* MSE was refused: dial in the clear */
    uint8_t  use_utp; /* TCP did not connect: dial over uTP */
    uint8_t  origin; /* PEER_FROM_* */
};

/* Where a peer's address came from, for the log. */
enum {
    PEER_FROM_TRACKER = 0,
    PEER_FROM_PEX,
    PEER_FROM_DHT,
    PEER_FROM_DIRECT,    /* x.pe of a magnet link */
    PEER_FROM_INCOMING,  /* it dialed us */
    PEER_FROM_COUNT
};

static const char *const g_origin_names[PEER_FROM_COUNT] = {
    "tracker", "pex", "dht", "direct", "incoming"};

static const char *peer_origin_name(const peer_t *p) {
    return p->origin < PEER_FROM_COUNT ? g_origin_names[p->origin] : "?";
}

/* How a dial (or an accepted peer) ended before PS_ACTIVE: one line each in
   the log, counted for the summary. The metadata fetch uses the same names. */
enum {
    DIAL_CONNECT_TIMEOUT = 0,
    DIAL_REFUSED,        /* an RST to the SYN */
    DIAL_CONNECT_ERROR,  /* another connect error: err= */
    DIAL_NO_SOCKET,      /* the connect could not even start */
    DIAL_MSE_FAILED,     /* MSE framing: mse_step= */
    DIAL_MSE_CLOSED,     /* closed or reset during MSE */
    DIAL_MSE_TIMEOUT,
    DIAL_BT_BAD,         /* not a BitTorrent handshake */
    DIAL_BT_CLOSED,      /* closed or reset before its handshake */
    DIAL_BT_TIMEOUT,
    DIAL_WRONG_HASH,     /* a handshake for another torrent */
    DIAL_OTHER,
    DIAL_REASONS
};

static const char *const g_dial_reason_names[DIAL_REASONS] = {
    "connect_timeout", "refused", "connect_error", "no_socket", "mse_failed",
    "mse_closed", "mse_timeout", "bt_bad", "bt_closed", "bt_timeout",
    "wrong_hash", "other"};

static const char *const g_peer_fail_names[PEER_FAIL_COUNT] = {
    "-", "connect", "eof", "recv_error", "mse_framing", "bad_handshake",
    "info_hash"};

static const char *peer_transport_name(const peer_t *p) {
    if (p->transport == TRANSPORT_UTP)
        return p->mse_active ? "utp-mse" : "utp";
    return p->mse_active ? "mse" : "plain";
}

static uint64_t ema_update(uint64_t previous, uint64_t sample) {
    if (sample >= previous)
        return previous + (sample - previous) * 3 / 10;
    return previous - (previous - sample) * 3 / 10;
}

struct torrent {
    metainfo_t   mi;
    piece_mgr_t *pm;
    storage_t   *store;

    uint8_t peer_id[20];

    peer_t  *peers[MAX_ACTIVE_PEERS];
    int      num_peers;

    struct peer_addr queue[MAX_PEER_QUEUE];
    int      qhead, qtail, qsize;

    /* O(1) membership test for the queue above (open addressing, tombstone
       deletion). Sized 2x MAX_PEER_QUEUE so a free slot always exists; a
       200-peer announce used to cost ~200k linear-scan comparisons here. */
    struct {
        uint32_t ip;
        uint16_t port;
        uint8_t  state; /* QH_EMPTY / QH_USED / QH_DEAD */
    } qhash[2 * MAX_PEER_QUEUE];
    uint32_t qhash_tombstones;

    struct {
        uint32_t ip;
        uint16_t port;
        uint64_t until_ms;
    } blocklist[PEER_BLOCKLIST_SIZE];
    uint32_t blocklist_next;
    uint64_t last_unblock_ms;

    struct {
        uint32_t ip;
        uint16_t port;
        uint8_t  origin;
        uint8_t  retries;
    } known[KNOWN_PEERS];
    uint32_t known_next, known_count;

    uint16_t listen_port;
    int      max_peers;

    /* Stats */
    uint64_t downloaded;
    uint64_t uploaded, upload_bps, last_uploaded;
    uint64_t upload_token_time;
    uint32_t upload_tokens, upload_cursor;
    int      upload_enabled, upload_only;
    seed_cache_t *seed_cache;
    uint32_t available_pieces; /* counted once a second */
    uint64_t last_pex_ms;
    uint64_t last_health_ms;
    uint64_t speed_bytes; /* accumulated since last speed update */
    uint64_t speed_bps;
    uint64_t speed_time_ms;
    uint64_t last_payload_ms;

    /* For the [dial] lines and their summary, since the start. */
    uint32_t dials, dials_ok, dials_retry_plain, dials_retry_utp;
    uint32_t dial_fail[DIAL_REASONS];
    uint32_t accepted, accepted_ok, accepted_failed, accept_refused;

    char     telemetry_tag[48];
    uint32_t telemetry_generation;
    uint64_t telemetry_last_ms;
    uint64_t telemetry_cb_bytes;
    uint64_t telemetry_verified_bytes;
    uint64_t telemetry_cb_work_us;
    uint64_t telemetry_cb_max_us;
    uint32_t telemetry_cb_calls;
    uint32_t telemetry_expired_requests;
    uint32_t telemetry_hedged_requests;
    uint32_t telemetry_cancelled_requests;
    uint32_t telemetry_released_requests;

    uint32_t request_pipeline_limit;
    /* Requests are curtailed by the application's install gate (PERF_PLAN
       7.2): peers idle through no fault of their own, so per-peer rate EMAs
       hold instead of decaying to bootstrap. */
    int      rate_freeze;
    /* Samples left to discard after a rate_freeze lift, ms of the 1 s
       sampling clock (RATE_FREEZE_RESUME_GUARD_MS); consumed by
       sample_peer_rates. */
    uint64_t rate_resume_guard_ms;
    uint32_t hedge_after_ms;
    uint32_t hedge_effective_ms; /* last adaptive threshold, for telemetry */
    uint32_t schedule_cursor;
    uint64_t last_hedge_ms;
    uint64_t last_stranded_ms;

    uint64_t last_tracker_ms;
    uint32_t last_tracker_count;   /* peers in the last announce reply */
    uint64_t tracker_interval_ms;  /* what the tracker asked for; 0 none */
    uint64_t last_connect_ms;

    socket_t listen_fd;
    /* uTP: one libutp context on one UDP socket, the TCP port's number. NULL
       when the socket could not be opened: TCP only then. */
    utp_context *utp;
    socket_t     utp_fd;
    uint64_t     last_utp_ms;
    uint16_t     utp_port; /* the UDP port, to open again on */
    /* Equinox: after the console slept, the sockets returned EPIPE on every
       send and a poll on them came back at once. A broken listening socket
       is closed at once and opened again on the same port, at most every
       SOCKET_REOPEN_MS; torrent_network_reset asks for it from any thread. */
    int          utp_broken, listen_broken;
    atomic_int   network_reset; /* NET_RESET_*, 0 for none */
    uint64_t     last_reopen_ms;
    uint64_t     last_tick_ms;
    int64_t      last_tick_wall;    /* time(NULL) then */
    uint64_t     gap_from_ms;       /* the last tick before the gap */
    uint64_t     last_reset_ms;
    uint64_t     no_peers_since_ms; /* queued, none connected, since */
    int          no_peers_resets;   /* in a row, for the wait */
    int          resetting;         /* resume_reset is closing the peers */
    int          reannounce_now;
    /* Equinox: TCP sockets allowed at once, 0 for no limit. Set where the
       Switch socket pool ran out (ENOBUFS), raised by one every
       TCP_CEILING_RAISE_MS without it. */
    int          tcp_ceiling;
    uint64_t     tcp_ceiling_ms;

    /* Equinox: the search of this torrent on the shared DHT engine (dht.h);
       NULL for a private torrent or when the engine cannot start. */
    dht_session_t *dht;
    uint32_t       dht_peers; /* found by the DHT and queued, each once */

    /* The announce in flight, or NULL. See announce_job_t. */
    struct announce_job *announce;
    int             tracker_started_event_sent;
    int             tracker_completed_event_sent;
    uint32_t startup_verify_index;
    int      startup_verifying;
    /* Sum of piece lengths lying entirely in skipped storage ranges (SKIP
       files, consumed SINK prefixes). Constant after startup; computed once
       the startup scan (or fast-resume preset) has run, because the scan is
       what pre-marks those pieces done. */
    uint64_t skipped_bytes;
    /* Set when startup verification finished with every piece already valid
       on disk: the resume path then skips the final verification pass, which
       would re-read and re-hash the exact same bytes a second time. */
    int      startup_verified_all;
    int      fast_resume_preset;
    uint32_t final_verify_index;
    int      final_verifying;
    int      fatal_error;
    char     error[256];

};

static void broadcast_have(torrent_t *t, uint32_t idx);

/* Test hook: how long a failed peer stays blocked. */
static uint32_t g_blocklist_ms = PEER_BLOCKLIST_MS;
static uint64_t g_no_peers_reset_ms = NO_PEERS_RESET_MS;

void torrent_debug_no_peers_reset_ms(uint32_t ms) {
    g_no_peers_reset_ms = ms ? ms : NO_PEERS_RESET_MS;
}

void torrent_debug_blocklist_ms(uint32_t ms) {
    g_blocklist_ms = ms ? ms : PEER_BLOCKLIST_MS;
}

static void blocklist_add(torrent_t *t, uint32_t ip, uint16_t port,
                          uint64_t now) {
    uint32_t index = t->blocklist_next++ % PEER_BLOCKLIST_SIZE;
    t->blocklist[index].ip = ip;
    t->blocklist[index].port = port;
    t->blocklist[index].until_ms = now + g_blocklist_ms;
}

static int blocklist_blocked(const torrent_t *t, uint32_t ip, uint16_t port,
                             uint64_t now) {
    for (uint32_t i = 0; i < PEER_BLOCKLIST_SIZE; ++i) {
        if (t->blocklist[i].ip == ip && t->blocklist[i].port == port &&
            t->blocklist[i].until_ms > now)
            return 1;
    }
    return 0;
}

/* ---- peer queue ---- */
#define QUEUE_HASH_CAP (2u * MAX_PEER_QUEUE)
enum { QH_EMPTY = 0, QH_USED = 1, QH_DEAD = 2 };

static uint32_t queue_hash_index(uint32_t ip, uint16_t port) {
    uint32_t h = ip * 2654435761u;
    h ^= (uint32_t)port * 40503u;
    return h & (QUEUE_HASH_CAP - 1);
}

static int queue_hash_contains(const torrent_t *t, uint32_t ip,
                               uint16_t port) {
    uint32_t idx = queue_hash_index(ip, port);
    for (uint32_t probe = 0; probe < QUEUE_HASH_CAP; probe++) {
        uint32_t slot = (idx + probe) & (QUEUE_HASH_CAP - 1);
        if (t->qhash[slot].state == QH_EMPTY)
            return 0;
        if (t->qhash[slot].state == QH_USED &&
            t->qhash[slot].ip == ip && t->qhash[slot].port == port)
            return 1;
    }
    return 0;
}

static void queue_hash_add_raw(torrent_t *t, uint32_t ip, uint16_t port) {
    uint32_t idx = queue_hash_index(ip, port);
    for (uint32_t probe = 0; probe < QUEUE_HASH_CAP; probe++) {
        uint32_t slot = (idx + probe) & (QUEUE_HASH_CAP - 1);
        if (t->qhash[slot].state != QH_USED) {
            if (t->qhash[slot].state == QH_DEAD && t->qhash_tombstones)
                t->qhash_tombstones--;
            t->qhash[slot].state = QH_USED;
            t->qhash[slot].ip    = ip;
            t->qhash[slot].port  = port;
            return;
        }
    }
}

/* Compact away tombstones by rehashing the live queue. Rare: fires only after
   QUEUE_HASH_CAP/4 deletions have accumulated. Keeping used+dead below
   capacity guarantees probes always hit an empty slot and terminate. */
static void queue_hash_rebuild(torrent_t *t) {
    memset(t->qhash, 0, sizeof(t->qhash));
    t->qhash_tombstones = 0;
    for (int i = 0; i < t->qsize; i++) {
        const struct peer_addr *a =
            &t->queue[(t->qhead + i) % MAX_PEER_QUEUE];
        queue_hash_add_raw(t, a->ip, a->port);
    }
}

static void queue_hash_add(torrent_t *t, uint32_t ip, uint16_t port) {
    if (t->qhash_tombstones > QUEUE_HASH_CAP / 4)
        queue_hash_rebuild(t);
    queue_hash_add_raw(t, ip, port);
}

static void queue_hash_remove(torrent_t *t, uint32_t ip, uint16_t port) {
    uint32_t idx = queue_hash_index(ip, port);
    for (uint32_t probe = 0; probe < QUEUE_HASH_CAP; probe++) {
        uint32_t slot = (idx + probe) & (QUEUE_HASH_CAP - 1);
        if (t->qhash[slot].state == QH_EMPTY)
            return;
        if (t->qhash[slot].state == QH_USED &&
            t->qhash[slot].ip == ip && t->qhash[slot].port == port) {
            t->qhash[slot].state = QH_DEAD;
            t->qhash_tombstones++;
            return;
        }
    }
}

/* Equinox test hook: a seed on 127.0.0.1 is a peer like any other. */
static int g_debug_loopback_peers;

void torrent_debug_loopback_peers(int on) { g_debug_loopback_peers = on; }

int torrent_peer_allowed(uint32_t ip, uint16_t port) {
    uint16_t host_port = ntohs(port);
    if (ip == 0 || ip == INADDR_NONE || host_port < 2)
        return 0;
    uint32_t host_ip = ntohl(ip);
    uint8_t first = (uint8_t)(host_ip >> 24);
    uint8_t second = (uint8_t)(host_ip >> 16);
    /* PiPEnx also drops 10/8, 172.16/12 and 192.168/16. Equinox keeps them:
       the seed is often the user's own PC on the same network. */
    return !(first == 0 || (first == 127 && !g_debug_loopback_peers) ||
             first >= 224 || (first == 169 && second == 254));
}

static int known_find(const torrent_t *t, uint32_t ip, uint16_t port) {
    for (uint32_t i = 0; i < t->known_count; i++)
        if (t->known[i].ip == ip && t->known[i].port == port)
            return (int)i;
    return -1;
}

static void known_add(torrent_t *t, uint32_t ip, uint16_t port,
                      uint8_t origin) {
    if (known_find(t, ip, port) >= 0)
        return;
    uint32_t i = t->known_next++ % KNOWN_PEERS;
    if (t->known_count < KNOWN_PEERS)
        t->known_count++;
    t->known[i].ip = ip;
    t->known[i].port = port;
    t->known[i].origin = origin;
    t->known[i].retries = 0;
}

/* front: dialed next. no_mse: MSE was refused, dial in the clear. use_utp:
   TCP did not connect, dial over uTP. */
static int queue_insert(torrent_t *t, uint32_t ip, uint16_t port, int front,
                        int no_mse, int use_utp, uint8_t origin) {
    if (!torrent_peer_allowed(ip, port))
        return 0;
    if (t->qsize >= MAX_PEER_QUEUE && !front) return 0;
    /* Dedup: skip if already queued or connected */
    if (queue_hash_contains(t, ip, port))
        return 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        if (t->peers[i] && t->peers[i]->addr.sin_addr.s_addr == ip &&
            t->peers[i]->addr.sin_port == port) return 0;
    }
    if (blocklist_blocked(t, ip, port, now_ms()))
        return 0;
    if (t->qsize >= MAX_PEER_QUEUE) {
        /* Full: one for the front drops the last, the one that waited least. */
        t->qtail = (t->qtail + MAX_PEER_QUEUE - 1) % MAX_PEER_QUEUE;
        queue_hash_remove(t, t->queue[t->qtail].ip, t->queue[t->qtail].port);
        t->qsize--;
    }
    int index;
    if (front) {
        t->qhead = (t->qhead + MAX_PEER_QUEUE - 1) % MAX_PEER_QUEUE;
        index = t->qhead;
    } else {
        index = t->qtail;
        t->qtail = (t->qtail + 1) % MAX_PEER_QUEUE;
    }
    t->queue[index].ip     = ip;
    t->queue[index].port   = port;
    t->queue[index].no_mse = (uint8_t)no_mse;
    t->queue[index].use_utp = (uint8_t)use_utp;
    t->queue[index].origin = origin;
    t->qsize++;
    queue_hash_add(t, ip, port);
    known_add(t, ip, port, origin);
    return 1;
}

static int queue_push(torrent_t *t, uint32_t ip, uint16_t port,
                      uint8_t origin) {
    return queue_insert(t, ip, port, 0, 0, 0, origin);
}

int torrent_add_peer(torrent_t *t, uint32_t ip, uint16_t port) {
    return queue_push(t, ip, port, PEER_FROM_DIRECT);
}

static int queue_pop(torrent_t *t, struct peer_addr *out) {
    if (t->qsize == 0) return 0;
    *out     = t->queue[t->qhead];
    t->qhead = (t->qhead + 1) % MAX_PEER_QUEUE;
    t->qsize--;
    queue_hash_remove(t, out->ip, out->port);
    return 1;
}

/* Once a second: a known peer whose block ended is queued again, up to
   KNOWN_PEER_RETRIES times. */
static void retry_unblocked(torrent_t *t, uint64_t now) {
    if (now - t->last_unblock_ms < 1000)
        return;
    t->last_unblock_ms = now;
    for (uint32_t i = 0; i < PEER_BLOCKLIST_SIZE; ++i) {
        if (!t->blocklist[i].until_ms || t->blocklist[i].until_ms > now)
            continue;
        t->blocklist[i].until_ms = 0;
        int k = known_find(t, t->blocklist[i].ip, t->blocklist[i].port);
        if (k < 0 || t->known[k].retries >= KNOWN_PEER_RETRIES)
            continue;
        if (queue_insert(t, t->known[k].ip, t->known[k].port, 0, 0, 0,
                         t->known[k].origin))
            t->known[k].retries++;
    }
}


static void cancel_duplicate_requests(torrent_t *t, uint32_t piece,
                                      uint32_t offset, uint32_t len) {
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *peer = t->peers[i];
        if (!peer || peer->state != PS_ACTIVE)
            continue;
        if (peer_cancel_block(peer, piece, offset, len)) {
            peer->telemetry_cancelled_requests++;
            t->telemetry_cancelled_requests++;
        }
    }
}

/* ---- callbacks ---- */
static void cb_block(void *ud, uint32_t idx, uint32_t off,
                     const uint8_t *data, uint32_t len) {
    torrent_t *t = (torrent_t*)ud;
    uint64_t started_us = telemetry_enabled() ? now_us() : 0;
    t->downloaded   += len;
    t->speed_bytes  += len;
    uint32_t block = off / BLOCK_SIZE;
    int already_had_block = piece_mgr_has_block(t->pm, idx, block);
    int duplicated = piece_mgr_block_request_count(t->pm, idx, block) > 1;
    int result = piece_mgr_got_block(t->pm, idx, off, data, len);
    if (result == 3) {
        /* Transient piece-buffer drop: the block is not stored and its
           request count was cleared for re-picking. The pipeline entries
           stay live, so duplicate (hedged) requests must NOT be cancelled
           here and the bytes must not count as received. */
    } else {
        if (result >= 1 && !already_had_block)
            t->last_payload_ms = now_ms();
        if (result >= 1 && duplicated)
            cancel_duplicate_requests(t, idx, off, len);
        if (result == 2)
            broadcast_have(t, idx);
    }
    if (started_us) {
        uint64_t elapsed_us = now_us() - started_us;
        t->telemetry_cb_bytes += len;
        t->telemetry_cb_work_us += elapsed_us;
        if (elapsed_us > t->telemetry_cb_max_us)
            t->telemetry_cb_max_us = elapsed_us;
        t->telemetry_cb_calls++;
        if (result == 2)
            t->telemetry_verified_bytes += (uint64_t)piece_len(t->pm, idx);
    }
    if (result < 0) {
        t->fatal_error = 1;
        snprintf(t->error, sizeof(t->error), "%s",
                 storage_error(t->store)[0]
                    ? storage_error(t->store)
                    : "piece processing failed");
    }
}

/* Applied-async-hash bookkeeping. Runs on the torrent thread from the
   piece manager's drain/flush/backpressure paths; piece.c already logged
   and reset. Mirrors cb_block's result==2 / result<0 handling. */
static void cb_hash_result(void *ud, uint32_t idx, int status) {
    torrent_t *t = (torrent_t*)ud;
    if (status == 2) {
        broadcast_have(t, idx);
        if (telemetry_enabled())
            t->telemetry_verified_bytes += (uint64_t)piece_len(t->pm, idx);
    }
    if (status < 0) {
        t->fatal_error = 1;
        snprintf(t->error, sizeof(t->error), "%s",
                 storage_error(t->store)[0]
                    ? storage_error(t->store)
                    : "piece processing failed");
    }
}


static void reset_telemetry_window(torrent_t *t, uint64_t now) {
    t->telemetry_generation = telemetry_generation();
    t->telemetry_last_ms = now;
    t->telemetry_cb_bytes = 0;
    t->telemetry_verified_bytes = 0;
    t->telemetry_cb_work_us = 0;
    t->telemetry_cb_max_us = 0;
    t->telemetry_cb_calls = 0;
    t->telemetry_expired_requests = 0;
    t->telemetry_hedged_requests = 0;
    t->telemetry_cancelled_requests = 0;
    t->telemetry_released_requests = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *peer = t->peers[i];
        if (!peer)
            continue;
        peer->telemetry_piece_bytes = 0;
        peer->telemetry_expired_requests = 0;
        peer->telemetry_hedged_requests = 0;
        peer->telemetry_cancelled_requests = 0;
        peer->telemetry_released_requests = 0;
    }
}

static int64_t last_piece_age_ms(uint64_t now, uint64_t last_piece_ms) {
    if (!last_piece_ms || last_piece_ms > now)
        return -1;
    return (int64_t)(now - last_piece_ms);
}

static void emit_telemetry(torrent_t *t, uint64_t now) {
    uint32_t generation = telemetry_generation();
    if (!telemetry_enabled()) {
        if (t->telemetry_generation != generation)
            reset_telemetry_window(t, now);
        return;
    }
    if (t->telemetry_generation != generation) {
        reset_telemetry_window(t, now);
        return;
    }
    uint64_t elapsed_ms = now - t->telemetry_last_ms;
    if (elapsed_ms < TELEMETRY_INTERVAL_MS)
        return;

    int connecting = 0, handshaking = 0, active = 0;
    int unchoked = 0, choked = 0, inflight = 0;
    int cooldown_peers = 0, penalized_peers = 0;
    uint64_t oldest_request_ms = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *p = t->peers[i];
        if (!p)
            continue;
        if (p->state == PS_CONNECTING) {
            connecting++;
            continue;
        }
        if (p->state == PS_HANDSHAKE) {
            handshaking++;
            continue;
        }
        if (p->state != PS_ACTIVE)
            continue;
        active++;
        if (p->am_choked) choked++; else unchoked++;
        if (p->request_cooldown_until_ms > now) cooldown_peers++;
        if (p->timeout_strikes > 0) penalized_peers++;
        inflight += p->pipeline_len;
        for (int j = 0; j < p->pipeline_len; ++j) {
            uint64_t requested = p->pipeline[j].requested_ms;
            if (requested <= now && now - requested > oldest_request_ms)
                oldest_request_ms = now - requested;
        }
    }

    uint32_t head = piece_mgr_head_piece(t->pm);
    uint32_t head_done = 0, head_total = 0, head_requested = 0;
    uint32_t head_request_copies = 0, head_hedged = 0;
    if (head != UINT32_MAX) {
        piece_slot_t *slot = &t->pm->slots[head];
        head_done = slot->num_blocks_done;
        head_total = slot->num_blocks;
        for (uint32_t block = 0; block < slot->num_blocks; ++block) {
            uint32_t requests = piece_mgr_block_request_count(
                t->pm, head, block);
            if (requests > 0)
                head_requested++;
            head_request_copies += requests;
            if (requests > 1)
                head_hedged++;
        }
    }

    uint64_t rx_bps = t->telemetry_cb_bytes * 1000 / (elapsed_ms + 1);
    uint64_t verified_bps = t->telemetry_verified_bytes * 1000 /
                            (elapsed_ms + 1);
    uint64_t cb_busy_permille = t->telemetry_cb_work_us * 1000 /
                                (elapsed_ms * 1000 + 1);
    telemetry_log("torrent", t->telemetry_tag,
        "interval_ms=%llu rx_bps=%llu verified_bps=%llu speed_bps=%llu "
        "connecting=%d handshaking=%d active=%d unchoked=%d choked=%d "
        "inflight=%d expired=%u oldest_request_ms=%llu peer_queue=%d "
        "cooldown_peers=%d penalized_peers=%d request_limit=%u "
        "lookahead=%u hedge_ms=%u "
        "hedged=%u cancelled=%u released=%u "
        "head_piece=%u head_done=%u head_total=%u head_requested=%u "
        "head_request_copies=%u head_hedged=%u "
        "piece_cb_calls=%u piece_cb_busy_permille=%llu piece_cb_max_us=%llu",
        (unsigned long long)elapsed_ms,
        (unsigned long long)rx_bps,
        (unsigned long long)verified_bps,
        (unsigned long long)t->speed_bps,
        connecting, handshaking, active, unchoked, choked, inflight,
        t->telemetry_expired_requests,
        (unsigned long long)oldest_request_ms,
        t->qsize, cooldown_peers, penalized_peers,
        t->request_pipeline_limit,
        t->pm->strict_order_lookahead, t->hedge_effective_ms,
        t->telemetry_hedged_requests,
        t->telemetry_cancelled_requests, t->telemetry_released_requests,
        head, head_done, head_total, head_requested,
        head_request_copies, head_hedged,
        t->telemetry_cb_calls, (unsigned long long)cb_busy_permille,
        (unsigned long long)t->telemetry_cb_max_us);

    int selected[MAX_ACTIVE_PEERS] = {0};
    int emitted = 0;
    for (int pass = 0; pass < 2 && emitted < MAX_PEER_TELEMETRY; ++pass) {
        for (int i = 0; i < MAX_ACTIVE_PEERS &&
                        emitted < MAX_PEER_TELEMETRY; ++i) {
            peer_t *peer = t->peers[i];
            if (!peer || peer->state != PS_ACTIVE || selected[i])
                continue;
            int unhealthy = peer->timeout_strikes > 0 ||
                            peer->telemetry_expired_requests > 0;
            if ((pass == 0) != unhealthy)
                continue;
            selected[i] = 1;
            emitted++;
            uint64_t peer_rx_bps = peer->telemetry_piece_bytes * 1000 /
                                   (elapsed_ms + 1);
            int64_t last_piece_age = last_piece_age_ms(
                now, peer->last_piece_ms);
            uint64_t cooldown_ms = peer->request_cooldown_until_ms > now
                                 ? peer->request_cooldown_until_ms - now : 0;
            telemetry_log("peer", t->telemetry_tag,
                "from=%s via=%s tx_bytes=%llu "
                "rx_bps=%llu pipeline=%d unchoked=%d "
                "expired=%u hedged=%u cancelled=%u released=%u strikes=%u "
                "cooldown_ms=%llu last_piece_age_ms=%lld",
                peer_origin_name(peer), peer_transport_name(peer),
                (unsigned long long)peer->uploaded,
                (unsigned long long)peer_rx_bps,
                peer->pipeline_len, !peer->am_choked,
                peer->telemetry_expired_requests,
                peer->telemetry_hedged_requests,
                peer->telemetry_cancelled_requests,
                peer->telemetry_released_requests,
                peer->timeout_strikes,
                (unsigned long long)cooldown_ms,
                (long long)last_piece_age);
        }
    }
    reset_telemetry_window(t, now);
}

static void cb_have(void *ud, uint32_t idx) {
    (void)ud; (void)idx;
}

static void cb_pex(void *user, peer_t *source, const uint8_t *compact,
                   uint32_t count) {
    torrent_t *t = (torrent_t*)user;
    (void)source;
    if (t->mi.is_private) return;
    uint32_t queued = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t ip;
        uint16_t port;
        memcpy(&ip, compact + i * 6, 4);
        memcpy(&port, compact + i * 6 + 4, 2);
        queued += (uint32_t)queue_push(t, ip, port, PEER_FROM_PEX);
    }
    log_msg("[pex] received=%u queued=%u\n", count, queued);
}

static void clear_request(void *ud, const block_req_t *req) {
    torrent_t *t = (torrent_t*)ud;
    if (!t || !req || req->index < 0 || req->offset < 0)
        return;
    piece_mgr_clear_block_requested(t->pm, (uint32_t)req->index,
                                    (uint32_t)req->offset / BLOCK_SIZE);
}

static void clear_peer_requests(torrent_t *t, peer_t *p) {
    if (!t || !p)
        return;
    for (int i = 0; i < p->pipeline_len; i++)
        clear_request(t, &p->pipeline[i]);
    p->pipeline_len = 0;
}

/* ---- peer_ctx helper ---- */

static void fill_ctx(torrent_t *t, peer_ctx_t *ctx) {
    ctx->info_hash   = t->mi.info_hash;
    ctx->peer_id     = t->peer_id;
    ctx->num_pieces  = t->mi.num_pieces;
    ctx->bf_bytes    = (t->mi.num_pieces + 7) / 8;
    ctx->our_bf      = t->pm->available_bf;
    ctx->have_bf     = t->pm->have_bf;
    ctx->listen_port = t->listen_port;
    /* t->dht is NULL for a private torrent and with the DHT off. */
    ctx->dht_port    = t->dht ? DHT_SHARED_PORT : 0;
    ctx->piece_length = (uint32_t)t->mi.piece_length;
    ctx->total_length = (uint64_t)t->mi.total_length;
    ctx->use_mse     = 1; /* MSE first, to reach peers that require it */
    ctx->private_torrent = t->mi.is_private;
    ctx->upload_only = t->upload_only;
    ctx->uploaded_total = &t->uploaded;
    ctx->on_pex      = cb_pex;
    ctx->pex_user    = t;
}

static void broadcast_have(torrent_t *t, uint32_t idx) {
    if (!bf_has(t->pm->available_bf, idx)) return;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (p && p->state == PS_ACTIVE)
            peer_send_have(p, idx);
    }
}


/* A verified piece: kept in the seed cache when there is one, so a piece
   that never reaches the card (installed as it downloads) can be uploaded.
   The piece it evicts stops being offered unless it is on the card. */
static void cache_verified(void *user, uint32_t index,
                           const uint8_t *data, uint32_t len) {
    torrent_t *t = (torrent_t*)user;
    if (!t->seed_cache || !t->upload_enabled)
        return;
    uint32_t old = seed_cache_put(t->seed_cache, index, data, len);
    if (old != UINT32_MAX &&
        !storage_range_readable(t->store, (int64_t)old * t->mi.piece_length,
                                (size_t)piece_len(t->pm, old)))
        bf_clear(t->pm->available_bf, old);
    bf_set(t->pm->available_bf, index);
}

static void count_available(torrent_t *t) {
    t->available_pieces = 0;
    for (uint32_t i = 0; i < t->pm->num_pieces; ++i)
        t->available_pieces += bf_has(t->pm->available_bf, i) ? 1u : 0u;
}

static int read_upload(void *user, uint32_t index, uint32_t offset,
                       uint8_t *out, uint32_t len) {
    torrent_t *t = (torrent_t*)user;
    const uint8_t *data = seed_cache_get(t->seed_cache, index);
    if (data) { memcpy(out, data + offset, len); return 1; }
    return storage_read(t->store, (int64_t)index * t->mi.piece_length + offset,
                        out, len) == (int)len;
}

void torrent_set_seed_cache_limit(torrent_t *t, uint64_t bytes) {
    if (!t || !t->pm || t->mi.piece_length <= 0) return;
    uint64_t slots64 = bytes / (uint64_t)t->mi.piece_length;
    uint32_t slots = slots64 < t->mi.num_pieces ? (uint32_t)slots64 : t->mi.num_pieces;
    if (!slots && !t->seed_cache) return;
    if (t->seed_cache && slots >= t->seed_cache->slots) return;
    if (t->seed_cache) {
        for (uint32_t i = 0; i < t->seed_cache->slots; ++i) {
            uint32_t index = t->seed_cache->indices[i];
            if (index != UINT32_MAX &&
                !storage_range_readable(t->store, (int64_t)index * t->mi.piece_length,
                                        (size_t)piece_len(t->pm, index)))
                bf_clear(t->pm->available_bf, index);
        }
        seed_cache_destroy(t->seed_cache);
        t->seed_cache = NULL;
    }
    if (slots)
        t->seed_cache = seed_cache_create(slots, (uint32_t)t->mi.piece_length);
    uint32_t allocated = t->seed_cache ? t->seed_cache->slots : 0;
    log_msg("[seed] cache slots=%u bytes=%llu requested_bytes=%llu\n",
            allocated, (unsigned long long)allocated * (uint64_t)t->mi.piece_length,
            (unsigned long long)slots * (uint64_t)t->mi.piece_length);
}

void torrent_set_upload_enabled(torrent_t *t, int enabled) {
    t->upload_enabled = !!enabled;
    if (!enabled) torrent_set_seed_cache_limit(t, 0);
}

/* Choking: the first UPLOAD_SLOTS interested peers are unchoked, the rest
   choked; then each sends at most one block, within UPLOAD_BYTES_PER_SEC. */
static void upload_tick(torrent_t *t, uint64_t now) {
    peer_ctx_t ctx; fill_ctx(t, &ctx);
    uint64_t elapsed = now - t->upload_token_time;
    uint64_t tokens = t->upload_tokens + elapsed * UPLOAD_BYTES_PER_SEC / 1000;
    t->upload_tokens = (uint32_t)(tokens > 65536 ? 65536 : tokens);
    t->upload_token_time = now;
    uint32_t slots = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE) continue;
        int unchoke = t->upload_enabled && p->peer_interested &&
                      slots < UPLOAD_SLOTS;
        if (unchoke) ++slots;
        if (!peer_set_choked(p, !unchoke)) p->state = PS_DEAD;
    }
    for (uint32_t j = 0; j < MAX_ACTIVE_PEERS; ++j) {
        uint32_t i = (t->upload_cursor + j) % MAX_ACTIVE_PEERS;
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE) continue;
        if (!peer_upload(p, &ctx, read_upload, t, &t->upload_tokens))
            p->state = PS_DEAD;
    }
    t->upload_cursor = (t->upload_cursor + 1) % MAX_ACTIVE_PEERS;
}

static int peer_slot_taken(const torrent_t *t, uint32_t ip, uint16_t port) {
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *p = t->peers[i];
        if (p && p->addr.sin_addr.s_addr == ip && p->addr.sin_port == port)
            return 1;
    }
    return 0;
}

static void slot_peer(torrent_t *t, peer_t *p) {
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        if (!t->peers[i]) {
            t->peers[i] = p;
            t->num_peers++;
            return;
        }
    }
    peer_destroy(p);
}

static void dial_no_socket(uint32_t ip, uint16_t port, uint8_t origin,
                           const char *net, int err, const char *next) {
    char tag[9];
    peer_tag(tag, ip, port);
    log_msg("[dial] peer=%s out from=%s via=-/%s result=no_socket how=- ms=0 "
            "err=%d mse_step=- next=%s\n", tag,
            origin < PEER_FROM_COUNT ? g_origin_names[origin] : "?", net, err,
            next);
}

/* A uTP connect that libutp refused or gave up on, as socket errors. */
#ifdef _WIN32
#define UTP_REFUSED_ERR WSAECONNREFUSED
#define UTP_TIMEDOUT_ERR WSAETIMEDOUT
#else
#define UTP_REFUSED_ERR ECONNREFUSED
#define UTP_TIMEDOUT_ERR ETIMEDOUT
#endif

static int dial_reason(const peer_t *p, peer_state_t state, int timed_out) {
    switch (state) {
    case PS_CONNECTING:
        if (timed_out || (p->fail == PEER_FAIL_CONNECT &&
                          p->fail_err == UTP_TIMEDOUT_ERR))
            return DIAL_CONNECT_TIMEOUT;
        if (p->fail == PEER_FAIL_CONNECT)
            return net_refused(p->fail_err) ? DIAL_REFUSED : DIAL_CONNECT_ERROR;
        return DIAL_OTHER;
    case PS_MSE:
        if (timed_out) return DIAL_MSE_TIMEOUT;
        return p->fail == PEER_FAIL_MSE ? DIAL_MSE_FAILED : DIAL_MSE_CLOSED;
    case PS_HANDSHAKE:
        if (timed_out) return DIAL_BT_TIMEOUT;
        if (p->fail == PEER_FAIL_HANDSHAKE) return DIAL_BT_BAD;
        if (p->fail == PEER_FAIL_INFO_HASH) return DIAL_WRONG_HASH;
        return DIAL_BT_CLOSED;
    default:
        return DIAL_OTHER;
    }
}

/* Takes the peer out of slot i. A dialed peer that dropped during MSE is
   dialed again at once in the clear, over the same transport; a TCP dial that
   never connected, over uTP; any other is blocked for a while. */
static void drop_peer(torrent_t *t, int i, uint64_t now, const char *why) {
    peer_t *p = t->peers[i];
    uint32_t ip = p->addr.sin_addr.s_addr;
    uint16_t port = p->addr.sin_port;
    int use_utp = p->transport == TRANSPORT_UTP;
    /* A uTP peer was marked dead by a callback: what it was doing then. */
    peer_state_t state = use_utp && p->state == PS_DEAD ? p->dead_from
                                                        : p->state;
    int retry_plain = state == PS_MSE && !p->incoming;
    int retry_utp = t->utp && !use_utp && !p->incoming &&
                    p->state == PS_CONNECTING;
    uint8_t origin = p->origin;
    char tag[9];
    peer_tag(tag, ip, port);
    unsigned long long ms = now > p->connect_time_ms
                          ? (unsigned long long)(now - p->connect_time_ms) : 0;
    int dialing = state != PS_ACTIVE && state != PS_DEAD;
    int reason = dialing ? dial_reason(p, state, strcmp(why, "timeout") == 0)
                         : DIAL_OTHER;
    const char *step = state != PS_MSE ? "-"
        : mse_step_name(p->fail == PEER_FAIL_MSE ? p->fail_step : p->mse.state);
    const char *how = p->fail >= 0 && p->fail < PEER_FAIL_COUNT
                    ? g_peer_fail_names[p->fail] : "?";
    const char *from = peer_origin_name(p);
    const char *via = state == PS_MSE || p->mse_active ? "mse" : "plain";
    int incoming = p->incoming, err = p->fail_err;
    if (!dialing && (p->last_recv_ms > p->connect_time_ms || p->uploaded))
        log_msg("[peer] closed (%s) peer=%s from=%s via=%s incoming=%d "
                "ms=%llu down=%llu up=%llu\n", why, tag, from,
                peer_transport_name(p), p->incoming, ms,
                (unsigned long long)p->downloaded,
                (unsigned long long)p->uploaded);
    clear_peer_requests(t, p);
    peer_destroy(p);
    t->peers[i] = NULL;
    t->num_peers--;
    const char *next_step = "blocked";
    if (t->resetting)
        next_step = "reset";
    else if (retry_plain && queue_insert(t, ip, port, 1, 1, use_utp, origin))
        next_step = "plain";
    /* MSE stays on: uTP with MSE is what gets past a network that resets
       BitTorrent over TCP. */
    else if (retry_utp && queue_insert(t, ip, port, 1, 0, 1, origin))
        next_step = "utp";
    else
        blocklist_add(t, ip, port, now);
    if (!dialing)
        return;
    if (incoming) {
        t->accepted_failed++;
    } else {
        t->dial_fail[reason]++;
        t->dials_retry_plain += next_step[0] == 'p';
        t->dials_retry_utp += next_step[0] == 'u';
    }
    log_msg("[dial] peer=%s %s from=%s via=%s/%s result=%s how=%s ms=%llu "
            "err=%d mse_step=%s next=%s\n", tag, incoming ? "in" : "out", from,
            via, use_utp ? "utp" : "tcp", g_dial_reason_names[reason], how, ms,
            err, step, next_step);
}

/* Upload-only: a peer that has everything, or says it only uploads, and
   asks nothing of us leaves its slot to one that does. */
static void drop_seed_only_peers(torrent_t *t, uint64_t now) {
    if (!t->upload_only) return;
    uint32_t bytes = (t->pm->num_pieces + 7) / 8;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE || p->peer_interested ||
            p->upload_count || p->upload_end || p->connect_time_ms > now ||
            now - p->connect_time_ms < SEED_PEER_GRACE_MS)
            continue;
        int complete = p->bf_bytes >= bytes;
        for (uint32_t b = 0; complete && b < bytes; ++b) {
            uint8_t mask = 255;
            if (b + 1 == bytes && t->pm->num_pieces % 8)
                mask = (uint8_t)(255u << (8 - t->pm->num_pieces % 8));
            complete = (p->bitfield[b] & mask) == mask;
        }
        if (complete || p->remote_upload_only)
            drop_peer(t, i, now, "seed");
    }
}

/* ut_pex to every peer that speaks it: up to PEX_SEND_MAX connected peers we
   can name with a port they listen on. */
static void flush_pex(torrent_t *t, uint64_t now) {
    if (t->mi.is_private ||
        (t->last_pex_ms && now - t->last_pex_ms < PEX_INTERVAL_MS))
        return;
    /* One more than sent: a peer is not told its own address. */
    uint8_t compact[(PEX_SEND_MAX + 1) * 6];
    const peer_t *source[PEX_SEND_MAX + 1];
    uint32_t count = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS && count <= PEX_SEND_MAX; i++) {
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE || (p->incoming && !p->listen_port))
            continue;
        uint16_t port = p->incoming ? htons(p->listen_port) : p->addr.sin_port;
        memcpy(compact + count * 6, &p->addr.sin_addr.s_addr, 4);
        memcpy(compact + count * 6 + 4, &port, 2);
        source[count++] = p;
    }
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE || !p->peer_ext_pex)
            continue;
        uint8_t others[PEX_SEND_MAX * 6];
        uint32_t n = 0;
        for (uint32_t k = 0; k < count && n < PEX_SEND_MAX; k++)
            if (source[k] != p)
                memcpy(others + 6 * n++, compact + 6 * k, 6);
        if (n == 0)
            continue;
        peer_send_pex(p, others, n);
        t->last_pex_ms = now;
    }
}


static int try_accept(torrent_t *t) {
    if (t->listen_fd == INVALID_SOCK)
        return 0;
    int accepted = 0;
    while (t->num_peers < t->max_peers) {
        struct sockaddr_in addr;
        socket_t fd = net_accept(t->listen_fd, &addr);
        if (fd == INVALID_SOCK)
            break;
        uint32_t ip = addr.sin_addr.s_addr;
        uint16_t port = addr.sin_port;
        if (blocklist_blocked(t, ip, port, now_ms()) ||
            peer_slot_taken(t, ip, port)) {
            t->accept_refused++;
            net_close(fd);
            continue;
        }
        peer_ctx_t ctx;
        fill_ctx(t, &ctx);
        peer_t *p = peer_create(fd, addr, &ctx);
        if (!p) {
            net_close(fd);
            continue;
        }
        p->incoming = 1;
        p->origin = PEER_FROM_INCOMING;
        peer_connected(p, &ctx);
        slot_peer(t, p);
        t->accepted++;
        accepted++;
    }
    return accepted;
}


static void send_keepalives(torrent_t *t, uint64_t now) {
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (!p || p->state != PS_ACTIVE)
            continue;
        uint64_t last = p->last_send_ms ? p->last_send_ms : p->connect_time_ms;
        if (last <= now && now - last >= KEEPALIVE_INTERVAL_MS)
            peer_send_keepalive(p);
    }
}

/* Count peers that have not reached PS_ACTIVE yet — the in-flight dials the
   burst connector is allowed to top up. */
static int count_connecting(const torrent_t *t) {
    int n = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (p && p->state != PS_ACTIVE && p->state != PS_DEAD)
            n++;
    }
    return n;
}

/* After a peer read: log the handshake that just finished, and give back the
   requests of a peer that choked us without the fast extension. */
static void peer_input_done(torrent_t *t, peer_t *p, peer_state_t before) {
    if (p->dht_port) {
        /* BEP 5 PORT: its DHT node may enter our routing table. */
        dht_add_node(p->addr.sin_addr.s_addr, htons(p->dht_port));
        p->dht_port = 0;
    }
    if (before != PS_ACTIVE && p->state == PS_ACTIVE) {
        const uint64_t now = now_ms();
        char tag[9];
        peer_tag(tag, p->addr.sin_addr.s_addr, p->addr.sin_port);
        if (p->incoming)
            t->accepted_ok++;
        else
            t->dials_ok++;
        log_msg("[peer] connected peer=%s from=%s via=%s incoming=%d "
                "ext=%d fast=%d ms=%llu\n", tag, peer_origin_name(p),
                peer_transport_name(p), p->incoming, p->supports_ext,
                p->supports_fast,
                (unsigned long long)(now > p->connect_time_ms
                                     ? now - p->connect_time_ms : 0));
    }
    if (p->am_choked && !p->supports_fast && p->pipeline_len > 0) {
        uint32_t released = (uint32_t)p->pipeline_len;
        clear_peer_requests(t, p);
        p->telemetry_released_requests += released;
        t->telemetry_released_requests += released;
        p->request_cooldown_until_ms = now_ms() + TIMEOUT_COOLDOWN_BASE_MS;
    }
}

/* ---- uTP (BEP 29) ----
 * libutp never touches the socket: it calls back to send datagrams and to
 * hand over bytes. A socket's userdata is its peer_t, the context's is the
 * torrent. A peer that fails inside a callback is only marked PS_DEAD (libutp
 * still holds its socket) and leaves its slot in the tick's sweep. */
static void utp_mark_dead(peer_t *p) {
    if (p->state != PS_DEAD) {
        p->dead_from = p->state;
        p->state = PS_DEAD;
    }
}

static int count_utp_peers(const torrent_t *t) {
    int n = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *p = t->peers[i];
        if (p && p->state != PS_DEAD && p->transport == TRANSPORT_UTP)
            n++;
    }
    return n;
}

/* TCP sockets the peers hold, a dead one too until the sweep closes it. */
static int count_tcp_sockets(const torrent_t *t) {
    int n = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *p = t->peers[i];
        if (p && p->transport == TRANSPORT_TCP)
            n++;
    }
    return n;
}

/* uTP dials of ours that have not connected yet. */
static int count_utp_dials(const torrent_t *t) {
    int n = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *p = t->peers[i];
        if (p && p->transport == TRANSPORT_UTP && !p->incoming &&
            p->state == PS_CONNECTING)
            n++;
    }
    return n;
}

static int count_unchoked_tcp(const torrent_t *t) {
    int n = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *p = t->peers[i];
        if (p && p->state == PS_ACTIVE && !p->am_choked &&
            p->transport == TRANSPORT_TCP)
            n++;
    }
    return n;
}

static uint64 utp_cb_sendto(utp_callback_arguments *a) {
    torrent_t *t = (torrent_t*)utp_context_get_userdata(a->context);
    if (t && t->utp_fd != INVALID_SOCK &&
        sendto(t->utp_fd, (const char*)a->buf, (int)a->len, 0, a->address,
               a->address_len) < 0 &&
        net_socket_broken(net_last_error()))
        t->utp_broken = 1; /* the tick opens a new one */
    return 0;
}

static uint64 utp_cb_on_read(utp_callback_arguments *a) {
    torrent_t *t = (torrent_t*)utp_context_get_userdata(a->context);
    peer_t *p = (peer_t*)utp_get_userdata(a->socket);
    if (t && p && p->state != PS_DEAD) {
        const peer_state_t before = p->state;
        peer_ctx_t ctx; fill_ctx(t, &ctx);
        if (peer_rbuf_append(p, a->buf, (uint32_t)a->len) < 0 ||
            peer_process(p, &ctx, cb_block, cb_have, t) < 0 ||
            !peer_flush(p)) {
            utp_mark_dead(p);
        } else {
            p->last_recv_ms = now_ms();
            peer_input_done(t, p, before);
        }
    }
    /* Always: libutp reopens its receive window on this. */
    utp_read_drained(a->socket);
    return 0;
}

static uint64 utp_cb_get_read_buffer_size(utp_callback_arguments *a) {
    peer_t *p = (peer_t*)utp_get_userdata(a->socket);
    /* What is buffered and not yet read: libutp takes it off its window. */
    return p ? p->rbuf_len - p->rbuf_head : 0;
}

static uint64 utp_cb_on_state_change(utp_callback_arguments *a) {
    torrent_t *t = (torrent_t*)utp_context_get_userdata(a->context);
    peer_t *p = (peer_t*)utp_get_userdata(a->socket);
    if (!t || !p) return 0;
    switch (a->state) {
    case UTP_STATE_CONNECT: {
        if (p->state != PS_CONNECTING) break;
        peer_ctx_t ctx; fill_ctx(t, &ctx);
        p->connect_time_ms = now_ms(); /* the handshake limit starts now */
        if (!peer_connected(p, &ctx))
            utp_mark_dead(p);
        break;
    }
    case UTP_STATE_WRITABLE:
        if (!peer_flush(p))
            utp_mark_dead(p);
        break;
    case UTP_STATE_EOF:
        if (!p->fail) p->fail = PEER_FAIL_EOF;
        utp_mark_dead(p);
        break;
    case UTP_STATE_DESTROYING:
        /* libutp frees the socket now: peer_destroy must not close it. */
        p->us = NULL;
        utp_mark_dead(p);
        break;
    }
    return 0;
}

static uint64 utp_cb_on_error(utp_callback_arguments *a) {
    peer_t *p = (peer_t*)utp_get_userdata(a->socket);
    if (p) {
        log_msg("[utp] peer error: %s\n", utp_error_code_names[a->error_code]);
        if (!p->fail) {
            p->fail = p->state == PS_CONNECTING ? PEER_FAIL_CONNECT : PEER_FAIL_RECV;
            p->fail_err = a->error_code == UTP_ECONNREFUSED ? UTP_REFUSED_ERR
                        : a->error_code == UTP_ETIMEDOUT    ? UTP_TIMEDOUT_ERR
                                                            : 0;
        }
        utp_mark_dead(p);
    }
    return 0;
}

/* A peer dialing in over uTP: 1 refuses it. The same cap as TCP. */
static uint64 utp_cb_on_firewall(utp_callback_arguments *a) {
    torrent_t *t = (torrent_t*)utp_context_get_userdata(a->context);
    if (!t)
        return 1;
    const struct sockaddr_in *addr = (const struct sockaddr_in*)a->address;
    if (!a->address || a->address->sa_family != AF_INET ||
        t->num_peers >= t->max_peers ||
        blocklist_blocked(t, addr->sin_addr.s_addr, addr->sin_port, now_ms()) ||
        peer_slot_taken(t, addr->sin_addr.s_addr, addr->sin_port) ||
        (!t->upload_only && count_utp_peers(t) >= MAX_UTP_PEERS)) {
        t->accept_refused++; /* counted as on TCP */
        return 1;
    }
    return 0;
}

static uint64 utp_cb_on_accept(utp_callback_arguments *a) {
    torrent_t *t = (torrent_t*)utp_context_get_userdata(a->context);
    struct sockaddr_in addr;
    socklen_t size = sizeof(addr);
    memset(&addr, 0, sizeof(addr));
    if (!t) {
        utp_close(a->socket);
        return 0;
    }
    /* The firewall callback checked the same, for the SYN; this is the
       connection libutp made of it. */
    if (t->num_peers >= t->max_peers ||
        utp_getpeername(a->socket, (struct sockaddr*)&addr, &size) != 0 ||
        addr.sin_family != AF_INET ||
        blocklist_blocked(t, addr.sin_addr.s_addr, addr.sin_port, now_ms()) ||
        peer_slot_taken(t, addr.sin_addr.s_addr, addr.sin_port)) {
        t->accept_refused++;
        utp_close(a->socket);
        return 0;
    }
    peer_ctx_t ctx; fill_ctx(t, &ctx);
    peer_t *p = peer_create_utp(a->socket, addr, &ctx);
    if (!p) {
        utp_close(a->socket);
        return 0;
    }
    p->incoming = 1;
    p->origin = PEER_FROM_INCOMING;
    utp_set_userdata(a->socket, p);
    t->accepted++;
    /* As on TCP: the first bytes tell an MSE peer from a plain one. */
    peer_connected(p, &ctx);
    slot_peer(t, p);
    return 0;
}

static uint64 utp_cb_get_udp_mtu(utp_callback_arguments *a) {
    (void)a;
    return 1500; /* libutp wants a real MTU above its 576 floor */
}

static uint64 utp_cb_get_milliseconds(utp_callback_arguments *a) {
    (void)a;
    return now_ms();
}

static uint64 utp_cb_get_microseconds(utp_callback_arguments *a) {
    (void)a;
    return now_us();
}

static uint64 utp_cb_get_random(utp_callback_arguments *a) {
    (void)a;
    uint32_t r;
    rand_bytes((uint8_t*)&r, sizeof(r));
    return r;
}

/* The uTP context and its UDP socket, on the port TCP listens on (or was
   asked for). Best effort: without them the engine is TCP only. */
static void utp_setup(torrent_t *t, uint16_t port) {
    t->utp_fd = net_udp_socket(port);
    if (t->utp_fd == INVALID_SOCK && port) {
        log_msg("[utp] UDP %u unavailable; using any port\n", (unsigned)port);
        t->utp_fd = net_udp_socket(0);
    }
    if (t->utp_fd == INVALID_SOCK) {
        log_msg("[utp] no UDP socket; TCP only\n");
        return;
    }
    t->utp = utp_init(2);
    if (!t->utp) {
        log_msg("[utp] no context; TCP only\n");
        net_close(t->utp_fd);
        t->utp_fd = INVALID_SOCK;
        return;
    }
    utp_context_set_userdata(t->utp, t);
    utp_set_callback(t->utp, UTP_SENDTO,               utp_cb_sendto);
    utp_set_callback(t->utp, UTP_ON_READ,              utp_cb_on_read);
    utp_set_callback(t->utp, UTP_GET_READ_BUFFER_SIZE, utp_cb_get_read_buffer_size);
    utp_set_callback(t->utp, UTP_ON_STATE_CHANGE,      utp_cb_on_state_change);
    utp_set_callback(t->utp, UTP_ON_ERROR,             utp_cb_on_error);
    utp_set_callback(t->utp, UTP_ON_FIREWALL,          utp_cb_on_firewall);
    utp_set_callback(t->utp, UTP_ON_ACCEPT,            utp_cb_on_accept);
    utp_set_callback(t->utp, UTP_GET_UDP_MTU,          utp_cb_get_udp_mtu);
    utp_set_callback(t->utp, UTP_GET_MILLISECONDS,     utp_cb_get_milliseconds);
    utp_set_callback(t->utp, UTP_GET_MICROSECONDS,     utp_cb_get_microseconds);
    utp_set_callback(t->utp, UTP_GET_RANDOM,           utp_cb_get_random);
    t->utp_port = net_local_port(t->utp_fd);
    log_msg("[utp] listening on UDP %u\n", (unsigned)t->utp_port);
}

/* Feed what arrived on the UDP socket to libutp, which runs the callbacks. */
static void utp_drain_socket(torrent_t *t) {
    uint8_t buf[2048];
    /* Bounded: Winsock reports an ICMP "port unreachable" for an earlier
       datagram as an error of this read, and the next read goes on. */
    for (int i = 0; i < 256; i++) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int n = (int)recvfrom(t->utp_fd, (char*)buf, (int)sizeof(buf), 0,
                              (struct sockaddr*)&from, &flen);
        if (n < 0) {
            if (net_would_block()) break;
            if (net_socket_broken(net_last_error())) {
                t->utp_broken = 1;
                break;
            }
            continue;
        }
        utp_process_udp(t->utp, buf, (size_t)n, (struct sockaddr*)&from, flen);
    }
    utp_issue_deferred_acks(t->utp);
}


/* Equinox: after the console slept, the peers, the sockets and the last
   tracker reply are stale, and the peers that failed meanwhile failed
   because of the network. Every peer is closed and queued again in front,
   over the transport it had, without a block; blocks set since
   RESET_WINDOW_MS before the gap are lifted, those peers queued at the
   back; the sockets are opened again and the tracker is asked at once. The
   pieces and the queue stay. Without this, the download sat at 0 peers
   after the wake until it was paused and resumed. NET_RESET_NO_PEERS only
   lifts the blocks: the network is not known to be gone then, and the
   tracker has its own starved interval. why: NET_RESET_*. */
static void resume_reset(torrent_t *t, uint64_t now, int why) {
    static const char *const names[] = {"?", "resume", "tick gap", "no peers",
                                        "poll failed"};
    int full = why != NET_RESET_NO_PEERS;
    uint64_t from = t->gap_from_ms && t->gap_from_ms < now ? t->gap_from_ms
                                                           : now;
    from = from > RESET_WINDOW_MS ? from - RESET_WINDOW_MS : 0;
    t->gap_from_ms = 0;
    struct {
        uint32_t ip;
        uint16_t port;
        uint8_t  use_utp, origin;
    } back[MAX_ACTIVE_PEERS];
    struct {
        uint32_t ip;
        uint16_t port;
    } lifted[PEER_BLOCKLIST_SIZE];
    int nback = 0, closed = 0, unblocked = 0, queued = t->qsize;
    t->resetting = 1; /* drop_peer neither queues nor blocks */
    for (int i = 0; full && i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *p = t->peers[i];
        if (!p)
            continue;
        if (!p->incoming) {
            back[nback].ip = p->addr.sin_addr.s_addr;
            back[nback].port = p->addr.sin_port;
            back[nback].use_utp = p->transport == TRANSPORT_UTP;
            back[nback].origin = p->origin;
            nback++;
        }
        drop_peer(t, i, now, "network reset");
        closed++;
    }
    t->resetting = 0;
    for (uint32_t i = 0; i < PEER_BLOCKLIST_SIZE; ++i) {
        uint64_t until = t->blocklist[i].until_ms;
        if (!until || until < from + g_blocklist_ms)
            continue;
        t->blocklist[i].until_ms = 0;
        lifted[unblocked].ip = t->blocklist[i].ip;
        lifted[unblocked].port = t->blocklist[i].port;
        unblocked++;
    }
    while (nback-- > 0)
        queue_insert(t, back[nback].ip, back[nback].port, 1, 0,
                     back[nback].use_utp, back[nback].origin);
    for (int i = 0; i < unblocked; ++i) {
        int k = known_find(t, lifted[i].ip, lifted[i].port);
        if (k >= 0)
            queue_insert(t, t->known[k].ip, t->known[k].port, 0, 0, 0,
                         t->known[k].origin);
    }
    t->last_reset_ms = now;
    t->no_peers_since_ms = 0;
    if (full) {
        t->utp_broken |= t->utp != NULL;
        t->listen_broken |= t->listen_port != 0;
        /* A wake: the shared DHT's UDP socket died the same way. Only then:
           a tick gap the DHT sees on its own, and a failed poll is one
           torrent's. A flag only: held (a stream, a runner) or stopped, the
           engine opens no socket. */
        if (t->dht && why == NET_RESET_RESUME)
            dht_engine_network_reset();
        t->last_reopen_ms = 0;
        t->reannounce_now = 1;
        t->last_connect_ms = 0;
    }
    log_msg("[net] resume reset (%s): %d peers closed, %d unblocked, "
            "%d queued (%d before)%s\n",
            names[why >= 0 && why <= NET_RESET_POLL ? why : 0], closed,
            unblocked, t->qsize, queued,
            full ? "; sockets and tracker next" : "");
}

/* Once a second, while downloading: peers queued and none connected for
   g_no_peers_reset_ms lifts the recent blocks (NET_RESET_NO_PEERS). Each
   time without a peer in between waits twice as long, at most 5 times the
   first: 60, 120, 240, then 300 s. */
static void no_peers_check(torrent_t *t, uint64_t now) {
    if (t->upload_only || t->pm->num_done == t->pm->num_pieces)
        return;
    int active = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS && !active; i++)
        active = t->peers[i] && t->peers[i]->state == PS_ACTIVE;
    if (active)
        t->no_peers_resets = 0;
    if (active || !t->qsize) {
        t->no_peers_since_ms = 0;
        return;
    }
    if (!t->no_peers_since_ms) {
        t->no_peers_since_ms = now;
        return;
    }
    uint64_t wait = g_no_peers_reset_ms << (t->no_peers_resets < 3
                                                ? t->no_peers_resets : 3);
    if (wait > 5 * g_no_peers_reset_ms)
        wait = 5 * g_no_peers_reset_ms;
    if (now - t->no_peers_since_ms < wait ||
        (t->last_reset_ms && now - t->last_reset_ms < wait))
        return;
    t->no_peers_resets += t->no_peers_resets < 3;
    log_msg("[net] %d peers queued and none connected for %llu s\n",
            t->qsize, (unsigned long long)((now - t->no_peers_since_ms) / 1000));
    atomic_store(&t->network_reset, NET_RESET_NO_PEERS);
}

/* Equinox: close the listening sockets that broke and open them again on
   their ports. libutp keeps its connections: they are addresses, not the
   socket. Without this, after the console slept, every uTP send failed with
   EPIPE and only the service destroying the engine brought peers back. */
static void sockets_check(torrent_t *t, uint64_t now) {
    int why = atomic_exchange(&t->network_reset, 0);
    if (why)
        resume_reset(t, now, why);
    if (t->utp_broken && t->utp_fd != INVALID_SOCK) {
        net_close(t->utp_fd);
        t->utp_fd = INVALID_SOCK;
    }
    if (t->listen_broken && t->listen_fd != INVALID_SOCK) {
        net_close(t->listen_fd);
        t->listen_fd = INVALID_SOCK;
    }
    if (!t->utp_broken && !t->listen_broken)
        return;
    if (t->last_reopen_ms && now - t->last_reopen_ms < SOCKET_REOPEN_MS)
        return;
    t->last_reopen_ms = now;
    if (t->utp_broken) {
        t->utp_fd = net_udp_socket(t->utp_port);
        t->utp_broken = t->utp_fd == INVALID_SOCK;
    }
    if (t->listen_broken) {
        t->listen_fd = net_tcp_listen(t->listen_port, LISTEN_BACKLOG);
        t->listen_broken = t->listen_fd == INVALID_SOCK;
    }
    log_msg("[net] sockets opened again: uTP UDP %u %s, TCP %u %s\n",
            (unsigned)t->utp_port, t->utp_broken ? "failed" : "ok",
            (unsigned)t->listen_port, t->listen_broken ? "failed" : "ok");
}

/* ---- connect next peer from queue ----
   Returns 1 if a queue entry was consumed (whether or not the connect
   succeeded), 0 when there is nothing to do (slots full or queue empty) so the
   burst caller can stop. */
static int try_connect(torrent_t *t) {
    if (t->num_peers >= t->max_peers) return 0;
    struct peer_addr next;
    /* Equinox: the first entry its transport has room for; the others wait at
       the back. After the console slept, a queue head of uTP retries held
       every dial slot for 9.5 s each and no TCP peer was dialed for minutes. */
    int tcp_room = !t->tcp_ceiling || count_tcp_sockets(t) < t->tcp_ceiling;
    int utp_room = t->utp && t->utp_fd != INVALID_SOCK &&
                   count_utp_peers(t) < MAX_UTP_PEERS &&
                   count_utp_dials(t) < UTP_DIALS_IN_FLIGHT;
    if (!tcp_room && !utp_room) return 0;
    for (int scanned = 0;; ) {
        if (!queue_pop(t, &next)) return 0;
        if (next.use_utp ? utp_room : tcp_room)
            break;
        queue_insert(t, next.ip, next.port, 0, next.no_mse, next.use_utp,
                     next.origin);
        if (++scanned >= DIAL_SCAN) return 0;
    }
    uint32_t ip = next.ip;
    uint16_t port = next.port;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ip;
    addr.sin_port = port;

    peer_ctx_t ctx; fill_ctx(t, &ctx);
    peer_t *p;
    t->dials++;
    if (next.use_utp) {
        struct UTPSocket *us = t->utp ? utp_create_socket(t->utp) : NULL;
        p = us ? peer_create_utp(us, addr, &ctx) : NULL;
        if (!p) {
            if (us) utp_close(us);
            t->dial_fail[DIAL_NO_SOCKET]++;
            dial_no_socket(ip, port, next.origin, "utp", 0, "blocked");
            blocklist_add(t, ip, port, now_ms());
            return 1;
        }
        /* Before the connect, so its first callback finds the peer. */
        utp_set_userdata(us, p);
        utp_connect(us, (struct sockaddr*)&addr, sizeof(addr));
    } else {
        socket_t fd = net_tcp_connect(&addr);
        if (fd == INVALID_SOCK) {
            int err = net_last_error();
            if (net_no_buffers(err)) {
                /* Equinox: the Switch socket pool is full (ENOBUFS at ~32
                   TCP sockets), not the peer's fault. TCP stays at this
                   count until it frees; the peer is dialed again later,
                   from the back of the queue. */
                int tcp = count_tcp_sockets(t);
                int ceiling = tcp > TCP_CEILING_FLOOR ? tcp : TCP_CEILING_FLOOR;
                if (t->tcp_ceiling != ceiling)
                    log_msg("[dial] socket pool full (err=%d) at %d TCP "
                            "sockets: at most %d for now\n", err, tcp, ceiling);
                t->tcp_ceiling = ceiling;
                t->tcp_ceiling_ms = now_ms();
                t->dial_fail[DIAL_NO_SOCKET]++;
                queue_insert(t, ip, port, 0, next.no_mse, 0, next.origin);
                return 0;
            }
            int to_utp = t->utp && queue_insert(t, ip, port, 1, 0, 1, next.origin);
            if (!to_utp)
                blocklist_add(t, ip, port, now_ms());
            t->dial_fail[DIAL_NO_SOCKET]++;
            t->dials_retry_utp += (uint32_t)to_utp;
            dial_no_socket(ip, port, next.origin, "tcp", err,
                           to_utp ? "utp" : "blocked");
            return 1;
        }
        p = peer_create(fd, addr, &ctx);
        if (!p) {
            net_close(fd);
            t->dial_fail[DIAL_OTHER]++;
            blocklist_add(t, ip, port, now_ms());
            return 1;
        }
    }

    p->dl_rate_bps = PIPELINE_BOOTSTRAP_BPS;
    p->origin = next.origin;
    if (next.no_mse)
        p->mse_enabled = 0;
    /* No per-dial log: the burst dialer fires up to 16 dials every 50 ms,
       and failures/timeouts are already logged. */
    slot_peer(t, p);
    return 1;
}

/* ---- schedule block requests ---- */
static uint32_t peer_pipeline_limit(const torrent_t *t, const peer_t *p) {
    /* Bandwidth-delay heuristic (PERF_PLAN 5.2): size the in-flight window to
       ~PIPELINE_TARGET_MS of the peer's measured download rate, so a fast peer
       gets a deep queue up to the ceiling while a slow peer holds only what it
       can service. Replaces the flat per-peer constant that pinned every peer
       at request_pipeline_limit regardless of speed. */
    /* Zero-delivery peers stay on a probe window until the first block
       arrives, no matter what the bootstrap rate says. */
    if (!p->last_piece_ms)
        return BOOTSTRAP_PIPELINE;
    uint64_t want = p->dl_rate_bps * PIPELINE_TARGET_MS / 1000 / BLOCK_SIZE;
    uint32_t ceiling = t->request_pipeline_limit; /* per-peer max in flight */
    if (want > ceiling)
        want = ceiling;
    /* Back off geometrically for peers that keep timing out. */
    uint32_t shifts = p->timeout_strikes > 2 ? 2 : p->timeout_strikes;
    want >>= shifts;
    return want < MIN_REQUEST_PIPELINE ? MIN_REQUEST_PIPELINE : (uint32_t)want;
}

static int peer_has_piece(const peer_t *peer, uint32_t piece) {
    return peer && piece / 8 < peer->bf_bytes &&
           bf_has(peer->bitfield, piece);
}

static int peer_has_request(const peer_t *peer, uint32_t piece,
                            uint32_t offset) {
    for (int i = 0; peer && i < peer->pipeline_len; ++i) {
        if (peer->pipeline[i].index == (int)piece &&
            peer->pipeline[i].offset == (int)offset)
            return 1;
    }
    return 0;
}

static void schedule_requests(torrent_t *t, peer_t *p, uint64_t now) {
    if (p->am_choked || p->state != PS_ACTIVE ||
        p->request_cooldown_until_ms > now)
        return;
    uint32_t limit = peer_pipeline_limit(t, p);
    uint32_t stalled = (uint32_t)-1;
    /* While a TCP peer sends to us, uTP peers stay off the head piece: LEDBAT
       must not hold its last blocks. They fill the pieces after it. */
    uint32_t exclude = UINT32_MAX;
    if (p->transport == TRANSPORT_UTP && count_unchoked_tcp(t) > 0)
        exclude = piece_mgr_head_piece(t->pm);
    while ((uint32_t)p->pipeline_len < limit) {
        uint32_t pidx = piece_mgr_pick_excluding(t->pm, p->bitfield,
                                                 p->bf_bytes, exclude);
        if (pidx == (uint32_t)-1) break;
        if (pidx == stalled) break;
        piece_mgr_mark_pending(t->pm, pidx);

        piece_slot_t *sl = &t->pm->slots[pidx];
        int64_t plen = piece_len(t->pm, pidx);
        uint32_t nb   = sl->num_blocks;
        int queued = 0;

        for (uint32_t b = 0; b < nb &&
                           (uint32_t)p->pipeline_len < limit; b++) {
            /* Skip blocks already received */
            if (piece_mgr_has_block(t->pm, pidx, b)) continue;
            if (piece_mgr_block_requested(t->pm, pidx, b)) continue;
            /* Skip blocks already in this peer's pipeline */
            uint32_t off  = b * BLOCK_SIZE;
            uint32_t blen = ((int64_t)off + BLOCK_SIZE <= plen)
                            ? BLOCK_SIZE : (uint32_t)(plen - off);
            int in_pipe = 0;
            for (int j = 0; j < p->pipeline_len; j++) {
                if (p->pipeline[j].index == (int)pidx &&
                    p->pipeline[j].offset == (int)off) { in_pipe = 1; break; }
            }
            if (in_pipe) continue;
            if (peer_request_block(p, pidx, off, blen)) {
                piece_mgr_mark_block_requested(t->pm, pidx, b);
                queued++;
            }
        }
        if (!queued) {
            stalled = pidx;
            continue;
        }
        stalled = (uint32_t)-1;
    }
}

static int piece_reachable(void *user, uint32_t piece) {
    const torrent_t *t = (const torrent_t*)user;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        const peer_t *peer = t->peers[i];
        if (peer && peer->state == PS_ACTIVE && peer_has_piece(peer, piece))
            return 1;
    }
    return 0;
}

static void schedule_all_peers(torrent_t *t, uint64_t now) {
    /* Equinox: the pieces in flight are capped, so one whose peers all left
       must give its place to a piece somebody has. Once a second. */
    if (now - t->last_stranded_ms >= 1000) {
        t->last_stranded_ms = now;
        piece_mgr_release_stranded(t->pm, piece_reachable, t);
    }
    uint32_t start = t->schedule_cursor++ % MAX_ACTIVE_PEERS;
    for (uint32_t n = 0; n < MAX_ACTIVE_PEERS; ++n) {
        uint32_t index = (start + n) % MAX_ACTIVE_PEERS;
        peer_t *peer = t->peers[index];
        if (peer)
            schedule_requests(t, peer, now);
    }
}

static uint32_t current_head_piece(const torrent_t *t) {
    return piece_mgr_head_piece(t->pm);
}

static int hedge_peer_better(const peer_t *peer, const peer_t *best) {
    if (!best)
        return 1;
    if (peer->timeout_strikes != best->timeout_strikes)
        return peer->timeout_strikes < best->timeout_strikes;
    if (peer->last_piece_ms != best->last_piece_ms)
        return peer->last_piece_ms > best->last_piece_ms;
    return peer->pipeline_len < best->pipeline_len;
}

static peer_t *pick_hedge_peer(torrent_t *t, const peer_t *primary,
                               uint32_t piece, uint32_t offset,
                               uint64_t now) {
    peer_t *best = NULL;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *peer = t->peers[i];
        if (!peer || peer == primary || peer->state != PS_ACTIVE ||
            peer->am_choked || peer->request_cooldown_until_ms > now ||
            !peer_has_piece(peer, piece) ||
            peer_has_request(peer, piece, offset) ||
            (uint32_t)peer->pipeline_len >= peer_pipeline_limit(t, peer))
            continue;
        if (hedge_peer_better(peer, best))
            best = peer;
    }
    return best;
}

static uint32_t head_blocks_remaining(const piece_mgr_t *pm, uint32_t head) {
    if (!pm || head >= pm->num_pieces)
        return 0;
    const piece_slot_t *sl = &pm->slots[head];
    if (!sl->num_blocks || sl->num_blocks_done >= sl->num_blocks)
        return 0;
    return sl->num_blocks - sl->num_blocks_done;
}

static int head_in_endgame(uint32_t remaining) {
    return remaining > 0 && remaining <= HEDGE_ENDGAME_REMAINING;
}

/* PERF_PLAN 5.1: hedge threshold derived from the swarm's measured block
   latency — median of per-peer latency EMAs times HEDGE_LATENCY_MULT, clamped
   to [HEDGE_ADAPTIVE_MIN_MS, hedge_after_ms]. */
static uint32_t adaptive_hedge_after_ms(const torrent_t *t) {
    uint32_t latencies[MAX_ACTIVE_PEERS];
    uint32_t count = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        const peer_t *peer = t->peers[i];
        if (peer && peer->state == PS_ACTIVE && peer->block_lat_ema_ms)
            latencies[count++] = peer->block_lat_ema_ms;
    }
    if (count < HEDGE_MIN_LATENCY_PEERS)
        return t->hedge_after_ms;
    /* Insertion sort — count <= MAX_ACTIVE_PEERS, runs at most 1/HEDGE_INTERVAL. */
    for (uint32_t i = 1; i < count; ++i) {
        uint32_t value = latencies[i];
        uint32_t j = i;
        while (j > 0 && latencies[j - 1] > value) {
            latencies[j] = latencies[j - 1];
            j--;
        }
        latencies[j] = value;
    }
    uint64_t threshold = (uint64_t)latencies[count / 2] * HEDGE_LATENCY_MULT;
    if (threshold < HEDGE_ADAPTIVE_MIN_MS)
        threshold = HEDGE_ADAPTIVE_MIN_MS;
    if (threshold > t->hedge_after_ms)
        threshold = t->hedge_after_ms;
    return (uint32_t)threshold;
}

static uint32_t hedge_after_ms_for(const torrent_t *t, int endgame) {
    uint32_t adaptive = adaptive_hedge_after_ms(t);
    if (!endgame)
        return adaptive;
    return adaptive < HEDGE_ENDGAME_AFTER_MS ? adaptive
                                             : HEDGE_ENDGAME_AFTER_MS;
}

static void schedule_hedged_requests(torrent_t *t, uint64_t now) {
    if (!t->hedge_after_ms)
        return;
    if (t->last_hedge_ms <= now &&
        now - t->last_hedge_ms < HEDGE_INTERVAL_MS)
        return;
    t->last_hedge_ms = now;
    uint32_t head = current_head_piece(t);
    if (head == UINT32_MAX)
        return;
    uint32_t remaining = head_blocks_remaining(t->pm, head);
    int endgame = head_in_endgame(remaining);
    uint32_t hedge_after_ms = hedge_after_ms_for(t, endgame);
    t->hedge_effective_ms = hedge_after_ms;
    uint32_t wanted = endgame ? HEDGE_ENDGAME_COPIES : 2;
    uint32_t tick_cap = endgame ? MAX_ENDGAME_HEDGES_PER_TICK
                                : MAX_HEDGES_PER_TICK;

    uint32_t outstanding = 0;
    piece_slot_t *headSlot = &t->pm->slots[head];
    for (uint32_t block = 0; block < headSlot->num_blocks; ++block) {
        if (piece_mgr_block_request_count(t->pm, head, block) > 1)
            outstanding++;
    }
    if (outstanding >= MAX_HEDGED_BLOCKS)
        return;
    uint32_t budget = MAX_HEDGED_BLOCKS - outstanding;
    if (budget > tick_cap)
        budget = tick_cap;
    uint32_t hedged = 0;
    for (int i = 0; i < MAX_ACTIVE_PEERS && hedged < budget; ++i) {
        peer_t *primary = t->peers[i];
        if (!primary || primary->state != PS_ACTIVE)
            continue;
        for (int j = 0; j < primary->pipeline_len && hedged < budget; ++j) {
            block_req_t request = primary->pipeline[j];
            if (request.index != (int)head || request.offset < 0 ||
                request.requested_ms > now ||
                now - request.requested_ms < hedge_after_ms)
                continue;
            uint32_t block = (uint32_t)request.offset / BLOCK_SIZE;
            if (piece_mgr_has_block(t->pm, head, block))
                continue;
            while (hedged < budget &&
                   piece_mgr_block_request_count(t->pm, head, block) <
                       wanted) {
                peer_t *candidate = pick_hedge_peer(
                    t, primary, head, (uint32_t)request.offset, now);
                if (!candidate)
                    break;
                if (!peer_request_block(candidate, head,
                                        (uint32_t)request.offset,
                                        (uint32_t)request.length))
                    break;
                piece_mgr_mark_block_requested(t->pm, head, block);
                candidate->telemetry_hedged_requests++;
                t->telemetry_hedged_requests++;
                hedged++;
            }
        }
    }
}

static int check_completion(torrent_t *t) {
    if (t->pm->num_done != t->pm->num_pieces) {
        t->final_verifying = 0;
        t->final_verify_index = 0;
        /* Downloading resumed after all — any later completion must go
           through the real final verification below. */
        t->startup_verified_all = 0;
        return 1;
    }

    /* Resume of an already-complete torrent: startup verification just read
       and hashed every piece from disk, so the final pass would produce the
       same answer at the cost of a second full disk scan. */
    if (t->startup_verified_all) {
        storage_finalize(t->store);
        return 0;
    }

    /* Fresh (or hash-scanned) download: every kept piece was SHA-1'd in RAM
       before the write. Flush stdio buffers and skip a second disk pass.
       Fast-resume bitfields were not hashed — those still need the pass. */
    if (!t->fast_resume_preset) {
        if (!storage_flush(t->store)) {
            /* Equinox: upstream returned 1 here and spun at 100% forever. */
            log_msg("[torrent] final storage flush failed\n");
            t->fatal_error = 1;
            snprintf(t->error, sizeof(t->error), "cannot flush the file");
            return -1;
        }
        log_msg("[torrent] final verification skipped (live hashes)\n");
        storage_finalize(t->store);
        return 0;
    }

    if (!t->final_verifying) {
        if (!storage_flush(t->store)) {
            /* Equinox: upstream returned 1 here and spun at 100% forever. */
            log_msg("[torrent] final storage flush failed\n");
            t->fatal_error = 1;
            snprintf(t->error, sizeof(t->error), "cannot flush the file");
            return -1;
        }
        t->final_verifying = 1;
        t->final_verify_index = 0;
        log_msg("[torrent] final verification started\n");
    }

    if (t->final_verify_index < t->pm->num_pieces) {
        uint32_t idx = t->final_verify_index;
        if (!piece_mgr_verify_piece(t->pm, idx)) {
            t->final_verifying = 0;
            t->final_verify_index = 0;
            return 1;
        }
        t->final_verify_index++;
        return 1;
    }

    storage_finalize(t->store);
    return 0;
}

/* ---- async tracker announce ----
 * tracker_announce_stats() blocks on the resolver and on tracker timeouts, so
 * each announce runs on its own thread. Equinox: the thread works on a job of
 * its own and never touches the torrent, so torrent_destroy does not have to
 * wait for it. A job the torrent let go of goes to the orphan list;
 * torrent_reap_announces joins those. */
typedef struct announce_job {
    pthread_t   thread;
    atomic_int  stop;   /* give up: polled between trackers and by curl */
    atomic_int  done;   /* the thread is about to return; count is final */
    metainfo_t  mi;     /* shallow copy: only the trackers and the info hash */
    uint8_t     peer_id[20];
    uint16_t    listen_port;
    int64_t     downloaded, left, uploaded;
    int         event;
    uint8_t     compact[200*6];
    uint32_t    count;
    tracker_scrape_t swarm;  /* what the trackers said: the interval */
    struct announce_job *next;
} announce_job_t;

static pthread_mutex_t g_orphans_mutex = PTHREAD_MUTEX_INITIALIZER;
static announce_job_t *g_orphans;

/* In front: a fresh tracker list would otherwise wait behind a long queue
   of older DHT and PEX peers (1000 queued at 1.5 dials/s: 11 min). */
static void announce_push_results(torrent_t *t, const uint8_t *compact,
                                  uint32_t n) {
    for (uint32_t i = 0; i < n; i++)
        queue_insert(t, *(uint32_t*)(compact+i*6), *(uint16_t*)(compact+i*6+4),
                     1, 0, 0, PEER_FROM_TRACKER);
}

/* The regular re-announce: the tracker's interval, kept within 5 to 30 min. */
static uint64_t tracker_reannounce_ms(const torrent_t *t) {
    uint64_t ms = t->tracker_interval_ms ? t->tracker_interval_ms
                                         : TRACKER_REANNOUNCE_MS;
    if (ms > TRACKER_REANNOUNCE_MS) ms = TRACKER_REANNOUNCE_MS;
    if (ms < TRACKER_STARVED_REANNOUNCE_MS) ms = TRACKER_STARVED_REANNOUNCE_MS;
    return ms;
}

/* Short of peers: fewer active than 5; or than a quarter of max_peers while
   the queue is short too (a long queue has peers enough to dial). */
static int tracker_few_peers(const torrent_t *t) {
    int few = t->max_peers / 4;
    if (few <= TRACKER_STARVED_ACTIVE_PEERS || t->qsize >= few)
        return TRACKER_STARVED_ACTIVE_PEERS;
    return few;
}

static int announce_cancelled(void *user) {
    return atomic_load(&((announce_job_t*)user)->stop);
}

static void *announce_worker(void *arg) {
    announce_job_t *job = (announce_job_t*)arg;
    job->count = tracker_announce_stats(
        &job->mi, job->peer_id, job->listen_port, job->downloaded, job->left,
        job->uploaded, job->compact, 200, job->event, announce_cancelled, job,
        &job->swarm);
    atomic_store(&job->done, 1);
    return NULL;
}

static void announce_orphan(announce_job_t *job) {
    pthread_mutex_lock(&g_orphans_mutex);
    job->next = g_orphans;
    g_orphans = job;
    pthread_mutex_unlock(&g_orphans_mutex);
}

void torrent_reap_announces(int wait) {
    pthread_mutex_lock(&g_orphans_mutex);
    announce_job_t *job = g_orphans;
    g_orphans = NULL;
    pthread_mutex_unlock(&g_orphans_mutex);
    while (job) {
        announce_job_t *next = job->next;
        if (wait)
            atomic_store(&job->stop, 1);
        if (wait || atomic_load(&job->done)) {
            pthread_join(job->thread, NULL);
            free(job);
        } else {
            announce_orphan(job);
        }
        job = next;
    }
}

/* Lets go of the announce in flight. It gets up to wait_ms to end here;
   after that it ends on its own, as an orphan. */
static void announce_release(torrent_t *t, int stop, uint32_t wait_ms) {
    announce_job_t *job = t->announce;
    if (!job)
        return;
    t->announce = NULL;
    if (stop)
        atomic_store(&job->stop, 1);
    uint64_t deadline = now_ms() + wait_ms;
    while (!atomic_load(&job->done) && now_ms() < deadline) {
        struct timespec nap = {0, 5 * 1000 * 1000};
        nanosleep(&nap, NULL);
    }
    if (atomic_load(&job->done)) {
        pthread_join(job->thread, NULL);
        free(job);
    } else {
        log_msg("[torrent] announce still busy, left to end on its own\n");
        announce_orphan(job);
    }
}

static void torrent_announce_totals(const torrent_t *t, int64_t *downloaded,
                                    int64_t *left) {
    int64_t total = t->mi.total_length;
    int64_t done = t->pm ? (int64_t)t->pm->completed_bytes : 0;
    if (done < 0)
        done = 0;
    if (done > total)
        done = total;
    *downloaded = (int64_t)t->downloaded;
    *left = total - done;
}

/* Kick off an announce. No-op if one is already in flight or the thread
   cannot start (the next due announce tries again).
   event TRACKER_EVENT_NONE becomes STARTED on the first announce. */
/* Announces left behind that have not ended yet. */
static int announce_orphans_busy(void) {
    int busy = 0;
    pthread_mutex_lock(&g_orphans_mutex);
    for (const announce_job_t *job = g_orphans; job; job = job->next)
        busy += !atomic_load(&((announce_job_t*)job)->done);
    pthread_mutex_unlock(&g_orphans_mutex);
    return busy;
}

static void announce_start(torrent_t *t, int64_t downloaded, int64_t left,
                           int event) {
    if (t->announce)
        return;
    /* While the resolver holds this many threads, one more would only join
       them: the next tick asks again. */
    if (announce_orphans_busy() >= TORRENT_ANNOUNCE_MAX_ORPHANS)
        return;
    announce_job_t *job = (announce_job_t*)calloc(1, sizeof(*job));
    if (!job)
        return;
    if (event == TRACKER_EVENT_NONE && !t->tracker_started_event_sent)
        event = TRACKER_EVENT_STARTED;
    job->mi = t->mi;
    memcpy(job->peer_id, t->peer_id, sizeof(job->peer_id));
    job->listen_port = t->listen_port;
    job->downloaded = downloaded;
    job->uploaded = (int64_t)t->uploaded;
    job->left = left;
    job->event = event;
    if (pthread_create(&job->thread, NULL, announce_worker, job) != 0) {
        log_msg("[torrent] announce thread spawn failed\n");
        free(job);
        return;
    }
    if (event == TRACKER_EVENT_STARTED)
        t->tracker_started_event_sent = 1;
    t->announce = job;
}

/* Drain a finished async announce into the peer queue. Called every tick. */
static void announce_collect(torrent_t *t) {
    announce_job_t *job = t->announce;
    if (!job || !atomic_load(&job->done))
        return;
    pthread_join(job->thread, NULL); /* publishes worker's writes */
    t->announce = NULL;
    int queued = t->qsize;
    announce_push_results(t, job->compact, job->count);
    t->last_tracker_count = job->count;
    if (job->swarm.interval > 0)
        t->tracker_interval_ms = (uint64_t)job->swarm.interval * 1000u;
    log_msg("[torrent] announce: %u peers, %d new in the queue (%d queued), "
            "next in %llu s or %llu s while under %d active\n", job->count,
            t->qsize - queued, t->qsize,
            (unsigned long long)(tracker_reannounce_ms(t) / 1000),
            (unsigned long long)((job->count ? TRACKER_STARVED_REANNOUNCE_MS
                                             : TRACKER_EMPTY_REANNOUNCE_MS) / 1000),
            tracker_few_peers(t));
    free(job);
}


/* Equinox: drain the peers the DHT found into the same queue as the
   trackers' and PEX's, under the same limits; the connect log names the
   origin. Called every tick, right after announce_collect. */
static void dht_collect(torrent_t *t) {
    if (!t->dht)
        return;
    uint8_t found[32][6];
    int n = dht_session_poll(t->dht, found, 32);
    for (int i = 0; i < n; i++) {
        uint32_t ip;
        uint16_t port;
        memcpy(&ip, found[i], 4);
        memcpy(&port, found[i] + 4, 2);
        if (queue_push(t, ip, port, PEER_FROM_DHT))
            t->dht_peers++; /* else known, blocked or the queue is full */
    }
}

/* ---- create ---- */

/* Sum of piece lengths lying entirely in skipped storage ranges. Storage
   configs are immutable for the torrent's life, so this is constant once the
   startup scan (or fast-resume preset) has pre-marked skipped pieces done. */
static void refresh_skipped_bytes(torrent_t *t) {
    uint64_t skipped = 0;
    const piece_mgr_t *pm = t->pm;
    for (uint32_t idx = 0; idx < pm->num_pieces; idx++) {
        int64_t plen = piece_len(pm, idx);
        int64_t abs_off = (int64_t)idx * pm->mi->piece_length;
        if (storage_range_skipped(pm->store, abs_off, (size_t)plen))
            skipped += (uint64_t)plen;
    }
    t->skipped_bytes = skipped;
}

torrent_t *torrent_create_ex(const metainfo_t *mi,
                             uint16_t listen_port,
                             const char *outdir,
                             const torrent_options_t *options) {
    torrent_t *t = (torrent_t*)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->listen_fd = INVALID_SOCK;
    t->utp_fd = INVALID_SOCK;
    net_init();
    memcpy(&t->mi, mi, sizeof(*mi));
    t->listen_port = listen_port;
    t->max_peers = options && options->max_peers &&
                   options->max_peers < MAX_PEERS
                 ? (int)options->max_peers : MAX_PEERS;
    t->startup_verifying = 1;
    t->request_pipeline_limit = options && options->request_pipeline_limit
                              ? options->request_pipeline_limit
                              : MAX_PIPELINE;
    if (t->request_pipeline_limit > MAX_PIPELINE)
        t->request_pipeline_limit = MAX_PIPELINE;
    if (t->request_pipeline_limit < MIN_REQUEST_PIPELINE)
        t->request_pipeline_limit = MIN_REQUEST_PIPELINE;
    t->hedge_after_ms = (options && options->hedge_after_ms)
                      ? options->hedge_after_ms : DEFAULT_HEDGE_AFTER_MS;
    t->hedge_effective_ms = t->hedge_after_ms;
    if (options && options->telemetry_tag)
        snprintf(t->telemetry_tag, sizeof(t->telemetry_tag), "%s",
                 options->telemetry_tag);
    else
        snprintf(t->telemetry_tag, sizeof(t->telemetry_tag), "-");
    reset_telemetry_window(t, now_ms());

    memcpy(t->peer_id, TORRENT_PEER_ID_PREFIX, 8);
    rand_bytes(t->peer_id + 8, 12);

    t->store = storage_open_ex(mi, outdir,
                               options ? options->files : NULL);
    if (!t->store) { free(t); return NULL; }

    t->pm = piece_mgr_create_ex(mi, t->store,
                                options ? options->strict_piece_order : 0,
                                options ? options->piece_order : NULL,
                                options ? options->piece_order_count : 0);
    if (!t->pm) { storage_close(t->store); free(t); return NULL; }
    t->pm->hash_result_cb = cb_hash_result;
    t->pm->hash_result_user = t;
    t->pm->verified_data_cb = cache_verified;
    t->pm->verified_data_user = t;
    if (options) {
        t->pm->request_allowed = options->request_allowed;
        t->pm->request_allowed_user = options->request_allowed_user;
        piece_mgr_set_strict_policy(t->pm,
                                    options->strict_order_lookahead,
                                    options->strict_fill_pending_first);
        if (options->max_inflight_pieces)
            piece_mgr_set_buf_limit(t->pm, options->max_inflight_pieces);
        if (options->have_bitfield &&
            options->have_bitfield_len == (mi->num_pieces + 7) / 8) {
            /* Fast resume: trust the bitfield saved at the last orderly
               teardown and skip the startup hash scan. startup_verified_all
               stays 0, so the final verification pass at completion still
               re-hashes everything.
               Equinox: pieces that lie in files the user left out count as
               done whatever the bitfield says (the scan this skips is what
               marked them upstream), and they are not what makes the final
               pass necessary. */
            for (uint32_t idx = 0; idx < mi->num_pieces; idx++) {
                int64_t plen = piece_len(t->pm, idx);
                if (storage_range_skipped(t->store, (int64_t)idx * mi->piece_length,
                                          (size_t)plen))
                    piece_mgr_check_existing(t->pm, idx);
            }
            uint32_t left_out = t->pm->num_done;
            piece_mgr_preset_have(t->pm, options->have_bitfield,
                                  options->have_bitfield_len);
            t->startup_verifying = 0;
            t->fast_resume_preset = t->pm->num_done > left_out;
            log_msg("[torrent] fast-resume: %u/%u pieces preset\n",
                    t->pm->num_done, t->pm->num_pieces);
        }
    }

    refresh_skipped_bytes(t);

    t->listen_fd = net_tcp_listen(listen_port, LISTEN_BACKLOG);
    if (t->listen_fd == INVALID_SOCK) {
        t->listen_port = 0;
        log_msg("[torrent] TCP listen on %u failed; incoming disabled\n",
                (unsigned)listen_port);
    } else {
        if (listen_port == 0)
            t->listen_port = net_local_port(t->listen_fd);
        log_msg("[torrent] listening on TCP %u\n", (unsigned)t->listen_port);
    }
    utp_setup(t, t->listen_port ? t->listen_port : listen_port);

    /* The DHT announces the port of the incoming connections (0 when the
       listen failed: a lookup only). A private torrent stays off it. */
    t->dht = mi->is_private ? NULL : dht_attach(mi->info_hash, t->listen_port);
    if (!mi->is_private && !t->dht)
        log_msg("[torrent] DHT unavailable: trackers only\n");

    /* Kick off the first tracker announce off-thread; peers are drained by
       announce_collect on an upcoming torrent_tick. */
    t->last_tracker_ms  = now_ms();
    t->speed_time_ms    = now_ms();
    {
        int64_t downloaded = 0, left = 0;
        torrent_announce_totals(t, &downloaded, &left);
        announce_start(t, downloaded, left, TRACKER_EVENT_NONE);
    }

    log_msg("[torrent] started: tracker announce dispatched, %d peers at most\n",
            t->max_peers);
    telemetry_log("torrent", t->telemetry_tag,
                  "event=start pieces=%u piece_bytes=%lld trackers=%u "
                  "tracker_peers=%u "
                  "request_limit=%u lookahead=%u pending_first=%d "
                  "hedge_after_ms=%u",
                  mi->num_pieces, (long long)mi->piece_length,
                  mi->num_trackers, 0u, t->request_pipeline_limit,
                  t->pm->strict_order_lookahead,
                  t->pm->strict_fill_pending_first, t->hedge_after_ms);
    return t;
}

torrent_t *torrent_create(const metainfo_t *mi,
                          uint16_t listen_port,
                          const char *outdir) {
    return torrent_create_ex(mi, listen_port, outdir, NULL);
}

void torrent_destroy(torrent_t *t) {
    if (!t) return;
    log_msg("[torrent] destroy begin\n");
    /* Equinox: the announce thread owns its job, so a tracker that does not
       answer (or a resolver that does not return) costs this teardown at
       most TORRENT_ANNOUNCE_WAIT_MS. The "completed" announce is not even
       cancelled: it is best effort and ends on its own.
       No event=stopped announce (upstream sends one). */
    /* Upload-only does not wait either: a closing seed must not hold the
       caller that wants its files. */
    if (t->announce && t->announce->event == TRACKER_EVENT_COMPLETED)
        announce_release(t, 0, 0);
    else if (t->upload_only)
        announce_release(t, 1, 0);
    else
        announce_release(t, 1, TORRENT_ANNOUNCE_WAIT_MS);
    if (t->dht) {
        dht_detach(t->dht);
        t->dht = NULL;
    }
    log_msg("[torrent] destroying peers\n");
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++)
        if (t->peers[i]) {
            peer_destroy(t->peers[i]);
            t->peers[i] = NULL;
        }
    log_msg("[torrent] peers destroyed\n");
    if (t->listen_fd != INVALID_SOCK) {
        net_close(t->listen_fd);
        t->listen_fd = INVALID_SOCK;
    }
    /* After the peers, which closed their uTP sockets: utp_destroy frees what
       is left, then the UDP socket goes. */
    if (t->utp) {
        utp_destroy(t->utp);
        t->utp = NULL;
    }
    if (t->utp_fd != INVALID_SOCK) {
        net_close(t->utp_fd);
        t->utp_fd = INVALID_SOCK;
    }
    piece_mgr_destroy(t->pm);
    t->pm = NULL;
    seed_cache_destroy(t->seed_cache);
    log_msg("[torrent] piece manager destroyed\n");
    storage_close(t->store);
    t->store = NULL;
    log_msg("[torrent] storage closed\n");
    /* NOTE: t->mi is a shallow copy of the caller's metainfo_t — the caller
     * owns the heap members (piece_hashes, files) and must call metainfo_free()
     * on its own copy. Freeing here would cause a double-free on exit. */
    free(t);
    log_msg("[torrent] destroy complete\n");
}

/* Per-peer download-rate EMA feeds the adaptive request pipeline
   (PERF_PLAN 5.2). Sampled from the monotonic `downloaded` counter, so it
   needs no telemetry to be enabled. While the install gate curtails
   requests (rate_freeze, PERF_PLAN 7.2) a peer's low throughput says
   nothing about the peer: keep the EMA and discard the interval, so
   pipelines regain their pre-gate depth immediately on resume. The first
   interval after a lift is still refill (the gate re-anchored its edge and
   the pipelines are filling back up), so it is discarded too — sampling a
   half-empty pipeline would ratchet the EMA and the pipeline depth down on
   every throttle cycle until the swarm crawled to a stop (F1). */
static void sample_peer_rates(torrent_t *t, uint64_t elapsed_ms, uint64_t now) {
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (!p) continue;
        if (t->rate_freeze) {
            t->rate_resume_guard_ms = 0;
            p->rate_last_downloaded = p->downloaded;
            continue;
        }
        if (t->rate_resume_guard_ms) {
            uint64_t consumed = elapsed_ms > t->rate_resume_guard_ms
                              ? t->rate_resume_guard_ms : elapsed_ms;
            t->rate_resume_guard_ms -= consumed;
            p->rate_last_downloaded = p->downloaded;
            continue;
        }
        uint64_t sample = (p->downloaded - p->rate_last_downloaded) * 1000 /
                          (elapsed_ms + 1);
        uint64_t next = ema_update(p->dl_rate_bps, sample);
        /* The EMA has a fixed point: pipeline is sized from the rate, so a
           peer whose window stays full can never measure faster than the
           window allows. When the window is the binding constraint — kept
           full, delivering, no strikes, no recent expiries, below the
           ceiling — grow the estimate multiplicatively so a healthy peer
           ramps instead of plateauing at its first measured rate. */
        uint32_t limit = peer_pipeline_limit(t, p);
        if (sample > 0 && p->timeout_strikes == 0 &&
            limit < t->request_pipeline_limit &&
            (uint32_t)p->pipeline_len * 4 >= limit * 3 &&
            (p->last_expiry_ms == 0 ||
             now - p->last_expiry_ms >= STRIKE_GRACE_MS)) {
            uint64_t grown = p->dl_rate_bps * 3 / 2;
            if (next < grown)
                next = grown;
        }
        p->dl_rate_bps = next;
        p->rate_last_downloaded = p->downloaded;
    }
}

/* Penalty for a peer whose requests just expired: strike + request
   cooldown (TIMEOUT_DISCONNECT_STRIKES then drops the peer). Skipped when
   the expiry says nothing about the peer: while the install gate curtails
   admission (rate_freeze) a drained pipeline times out on gate pacing, not
   peer health — punishing it here ratcheted slow-WiFi swarms into
   cooldown cycles and a dead download (F1). Same for a peer that is
   actively delivering: the expired requests were just queued too deep.
   Expired blocks always return to the pool either way; only the penalty
   is skipped.

   While the peer is already in an active cooldown (request_cooldown_until_ms > now),
   subsequent expiries belong to the same stalled in-flight pipeline window.
   We maintain the cooldown so no new requests are admitted while the stall
   persists, but avoid stacking multiple strikes for the same timeout episode
   (#95). */
static uint64_t request_expiry_penalty(torrent_t *t, peer_t *p, uint64_t now) {
    if (t->rate_freeze)
        return 0;
    if (p->last_piece_ms && p->last_piece_ms <= now &&
        now - p->last_piece_ms < STRIKE_GRACE_MS)
        return 0;
    if (p->request_cooldown_until_ms <= now && p->timeout_strikes != UINT32_MAX)
        p->timeout_strikes++;
    uint32_t strikes = p->timeout_strikes > 0 ? p->timeout_strikes : 1;
    uint64_t cooldown = TIMEOUT_COOLDOWN_BASE_MS *
                        (uint64_t)strikes;
    return cooldown > TIMEOUT_COOLDOWN_MAX_MS ? TIMEOUT_COOLDOWN_MAX_MS
                                              : cooldown;
}

int torrent_tick(torrent_t *t) {
    if (t->fatal_error)
        return -1;
    if (t->startup_verifying) {
        uint64_t verify_start = now_ms();
        while (t->startup_verify_index < t->pm->num_pieces) {
            piece_mgr_check_existing(t->pm, t->startup_verify_index);
            t->startup_verify_index++;
            if (now_ms() - verify_start >= STARTUP_VERIFY_BUDGET_MS)
                break;
        }
        if (t->startup_verify_index >= t->pm->num_pieces) {
            t->startup_verifying = 0;
            t->startup_verified_all =
                t->pm->num_done == t->pm->num_pieces;
            log_msg("[torrent] startup verification complete: %u/%u pieces\n",
                    t->pm->num_done, t->pm->num_pieces);
        }
    }

    /* Apply finished off-thread piece hashes (write + mark done) before the
       completion check so the last piece completes in the same tick. */
    piece_mgr_drain_hash_results(t->pm);

    if (!t->upload_only && t->pm->num_done == t->pm->num_pieces) {
        int result = check_completion(t);
        if (result) return result;
        if (!t->tracker_completed_event_sent) {
            /* Equinox: do not hold the completion for an announce that is
               still out; "completed" goes out best effort. */
            announce_collect(t);
            announce_release(t, 1, 0);
            int64_t downloaded = 0, left = 0;
            torrent_announce_totals(t, &downloaded, &left);
            announce_start(t, downloaded, left,
                left == 0 ? TRACKER_EVENT_COMPLETED : TRACKER_EVENT_NONE);
            t->tracker_completed_event_sent = 1;
        }
        return result;
    }

    uint64_t now = now_ms();
    /* The wall clock too: the monotonic one may stand still while the
       console sleeps. */
    int64_t wall = (int64_t)time(NULL);
    uint64_t gap = t->last_tick_ms ? now - t->last_tick_ms : 0;
    if (t->last_tick_ms && t->last_tick_wall && wall > t->last_tick_wall &&
        (uint64_t)(wall - t->last_tick_wall) * 1000 > gap)
        gap = (uint64_t)(wall - t->last_tick_wall) * 1000;
    t->last_tick_wall = wall;
    if (gap >= TICK_GAP_MS) {
        log_msg("[net] no tick for %llu s (the console slept, or the "
                "engine was not ticked)\n",
                (unsigned long long)(gap / 1000));
        t->gap_from_ms = t->last_tick_ms;
        atomic_store(&t->network_reset, NET_RESET_GAP);
    }
    t->last_tick_ms = now;
    sockets_check(t, now);

    /* Speed update every 1 second */
    if (now - t->speed_time_ms >= 1000) {
        uint64_t elapsed_ms = now - t->speed_time_ms;
        uint64_t sample_bps = t->speed_bytes * 1000 / (elapsed_ms + 1);
        t->speed_bps      = ema_update(t->speed_bps, sample_bps);
        t->speed_bytes    = 0;
        sample_peer_rates(t, elapsed_ms, now);
        t->speed_time_ms  = now;
        t->upload_bps = (t->uploaded - t->last_uploaded) * 1000 / (elapsed_ms + 1);
        t->last_uploaded = t->uploaded;
        count_available(t);
        no_peers_check(t, now);
    }
    emit_telemetry(t, now);
    if (now - t->last_health_ms >= HEALTH_INTERVAL_MS) {
        int from[PEER_FROM_COUNT] = {0};
        int active = 0, mse = 0, utp = 0, interested = 0, unchoked = 0;
        for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
            peer_t *p = t->peers[i];
            if (!p || p->state != PS_ACTIVE)
                continue;
            active++;
            mse += p->mse_active;
            utp += p->transport == TRANSPORT_UTP;
            interested += p->peer_interested;
            unchoked += !p->peer_choked;
            if (p->origin < PEER_FROM_COUNT)
                from[p->origin]++;
        }
        log_msg("[torrent] peers active=%d of %d tracker=%d pex=%d dht=%d "
                "direct=%d incoming=%d mse=%d plain=%d utp=%d queued=%d | "
                "upload interested=%d unchoked=%d bps=%llu total=%llu\n",
                active, t->max_peers, from[PEER_FROM_TRACKER],
                from[PEER_FROM_PEX], from[PEER_FROM_DHT],
                from[PEER_FROM_DIRECT], from[PEER_FROM_INCOMING], mse,
                active - mse, utp, t->qsize, interested, unchoked,
                (unsigned long long)t->upload_bps,
                (unsigned long long)t->uploaded);
        int blocked = 0;
        for (uint32_t b = 0; b < PEER_BLOCKLIST_SIZE; ++b)
            blocked += t->blocklist[b].until_ms > now;
        char fails[512];
        size_t at = 0;
        fails[0] = 0;
        for (int k = 0; k < DIAL_REASONS && at < sizeof(fails); k++) {
            if (t->dial_fail[k])
                at += (size_t)snprintf(fails + at, sizeof(fails) - at, " %s=%u",
                                       g_dial_reason_names[k], t->dial_fail[k]);
        }
        char hash[9];
        hash8(hash, t->mi.info_hash);
        log_msg("[dial] summary hash=%s connected=%d connecting=%d queued=%d "
                "blocked=%d down_bps=%llu up_bps=%llu | out dials=%u ok=%u "
                "retry_plain=%u retry_utp=%u | in accepted=%u ok=%u failed=%u refused=%u "
                "| fails:%s\n", hash, active, count_connecting(t), t->qsize,
                blocked, (unsigned long long)t->speed_bps,
                (unsigned long long)t->upload_bps, t->dials, t->dials_ok,
                t->dials_retry_plain, t->dials_retry_utp, t->accepted, t->accepted_ok,
                t->accepted_failed, t->accept_refused, fails[0] ? fails : " none");
        t->last_health_ms = now;
    }
    retry_unblocked(t, now);
    if (t->tcp_ceiling && now - t->tcp_ceiling_ms >= TCP_CEILING_RAISE_MS) {
        t->tcp_ceiling_ms = now;
        if (++t->tcp_ceiling >= t->max_peers)
            t->tcp_ceiling = 0;
    }
    if (t->utp && now - t->last_utp_ms >= UTP_TIMEOUT_INTERVAL_MS) {
        utp_check_timeouts(t->utp);
        t->last_utp_ms = now;
    }

    /* Re-announce tracker off-thread. Drain a finished run, then start the
       next one if due and none is in flight — never block the event loop. */
    announce_collect(t);
    dht_collect(t);
    if (!t->announce) {
        uint64_t since = now - t->last_tracker_ms;
        /* After a reset: at once, then every SOCKET_REOPEN_MS while the
           announce cannot start, not every tick. */
        int due = since >= tracker_reannounce_ms(t) ||
                  (t->reannounce_now && since >= SOCKET_REOPEN_MS);
        /* Not yet due on the tracker's interval, but past the starved
           window: re-announce early if we are short on active peers. The
           starved-window gate both rate-limits the tracker and keeps this
           active-peer count off the per-tick hot path. */
        if (!due && since >= (t->last_tracker_count
                                  ? TRACKER_STARVED_REANNOUNCE_MS
                                  : TRACKER_EMPTY_REANNOUNCE_MS)) {
            const int few = tracker_few_peers(t);
            int active = 0;
            for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
                peer_t *p = t->peers[i];
                if (p && p->state == PS_ACTIVE && ++active >= few)
                    break;
            }
            if (active < few) {
                due = 1;
                log_msg("[torrent] peer-starved (active=%d of %d), "
                        "re-announcing early\n", active, few);
            }
        }
        if (due) {
            int64_t downloaded = 0, left = 0;
            torrent_announce_totals(t, &downloaded, &left);
            announce_start(t, downloaded, left, TRACKER_EVENT_NONE);
            t->last_tracker_ms = now;
            /* Not started (too many lookups busy): the next tick asks. */
            if (t->announce)
                t->reannounce_now = 0;
        }
    }

    /* Connect new peers — dial in a burst up to CONNECT_IN_FLIGHT sockets so a
       large announce is worked through in ~one pass instead of one peer per
       interval. Stops early when the queue drains or all slots are full. */
    drop_seed_only_peers(t, now);
    if (now - t->last_connect_ms >= CONNECT_INTERVAL_MS) {
        int budget = CONNECT_IN_FLIGHT - count_connecting(t);
        for (int k = 0; k < budget; k++) {
            if (!try_connect(t))
                break;
        }
        t->last_connect_ms = now;
    }

    /* Build poll set. */
    struct pollfd pfds[MAX_ACTIVE_PEERS + 2];
    int           pfd_peer[MAX_ACTIVE_PEERS + 2];
    int npfd = 0;

    /* uTP peers have no socket of their own: their datagrams arrive on the
       shared UDP socket and libutp hands the bytes to the peer callbacks. */
    int utp_pfd_idx = -1;
    if (t->utp_fd != INVALID_SOCK) {
        pfds[npfd].fd      = t->utp_fd;
        pfds[npfd].events  = POLLIN;
        pfds[npfd].revents = 0;
        utp_pfd_idx = npfd++;
    }

    int listen_pfd_idx = -1;
    if (t->listen_fd != INVALID_SOCK) {
        pfds[npfd].fd      = t->listen_fd;
        pfds[npfd].events  = POLLIN;
        pfds[npfd].revents = 0;
        listen_pfd_idx = npfd++;
    }

    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (!p || p->state == PS_DEAD || p->transport == TRANSPORT_UTP)
            continue;
        pfds[npfd].fd     = p->fd;
        pfds[npfd].events = POLLIN |
            ((p->state == PS_CONNECTING || p->sbuf_len > 0) ? POLLOUT : 0);
        pfds[npfd].revents = 0;
        pfd_peer[npfd] = i;
        npfd++;
    }

    int r = poll(pfds, npfd, 10);
    if (r < 0) {
        /* Equinox: a socket gone bad, a peer's or a listener's, can fail the
           whole poll at once, every tick (libnx fails it for one fd that is
           not a socket). Reset the network, at most every SOCKET_REOPEN_MS,
           wait the 10 ms poll did not, and go on to the timeouts with no
           events, rather than spin. */
        int err = net_last_error();
        if (err != EINTR &&
            (!t->last_reset_ms || now - t->last_reset_ms >= SOCKET_REOPEN_MS)) {
            log_msg("[net] poll failed (%d)\n", err);
            t->last_reset_ms = now;
            atomic_store(&t->network_reset, NET_RESET_POLL);
        }
        for (int i = 0; i < npfd; i++)
            pfds[i].revents = 0;
        struct timespec nap = {0, 10 * 1000 * 1000};
        nanosleep(&nap, NULL);
    }

    if (listen_pfd_idx >= 0) {
        short ev = pfds[listen_pfd_idx].revents;
        if (ev & (POLLNVAL | POLLERR))
            t->listen_broken = 1;
        else if (ev & POLLIN)
            try_accept(t);
    }
    if (utp_pfd_idx >= 0) {
        short ev = pfds[utp_pfd_idx].revents;
        if (ev & POLLNVAL)
            t->utp_broken = 1;
        else if (ev & (POLLIN | POLLERR))
            utp_drain_socket(t);
    }

    peer_ctx_t ctx; fill_ctx(t, &ctx);

    /* Peer events (the listener is handled above) */
    for (int pi = 0; pi < npfd; pi++) {
        if (pi == listen_pfd_idx || pi == utp_pfd_idx) continue;
        if (!(pfds[pi].revents & (POLLIN|POLLOUT|POLLERR|POLLHUP))) continue;
        int slot = pfd_peer[pi];
        peer_t *p = t->peers[slot];
        if (!p) continue;

        int err = 0;
        const peer_state_t before = p->state;
        if (p->state != PS_CONNECTING && (pfds[pi].revents & POLLOUT) &&
            !peer_flush(p))
            err = -1;
        if (err == 0)
            err = peer_recv(p, &ctx, cb_block, cb_have, t);
        if (err < 0) {
            drop_peer(t, slot, now, "connection closed");
            continue;
        }
        peer_input_done(t, p, before);
    }

    /* Timeout sweep — separate pass after poll so last_recv_ms is fully updated */
    uint64_t now2 = now_ms();
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        peer_t *p = t->peers[i];
        if (!p) continue;
        /* Reclaim peers a failed send or a uTP callback flagged dead. */
        if (p->state == PS_DEAD) {
            drop_peer(t, i, now2, p->transport == TRANSPORT_UTP
                                      ? "utp closed" : "send failed");
            continue;
        }
        /* Replace unreachable peers quickly so they do not occupy every slot. */
        if (p->state == PS_CONNECTING || p->state == PS_MSE ||
            p->state == PS_HANDSHAKE) {
            uint64_t dial_limit = p->state != PS_CONNECTING
                ? HANDSHAKE_TIMEOUT_MS
                : p->transport == TRANSPORT_UTP ? UTP_CONNECT_TIMEOUT_MS
                                                : CONNECT_TIMEOUT_MS;
            if (p->connect_time_ms <= now2 &&
                now2 - p->connect_time_ms > dial_limit) {
                drop_peer(t, i, now2, "timeout");
            }
            continue;
        }
        if (p->state != PS_ACTIVE) continue;
        /* Evict dead-weight peers that keep us choked and idle: they occupy a
           slot a reachable, productive peer could use. Not while we upload
           to it, nor when we only upload. */
        if (p->am_choked && !t->upload_only && p->peer_choked) {
            uint64_t idle_ref = p->last_piece_ms ? p->last_piece_ms
                                                 : p->connect_time_ms;
            if (idle_ref <= now2 && now2 - idle_ref >= PEER_CHOKE_GIVEUP_MS) {
                log_msg("[torrent] peer evicted: choking us, idle %llums\n",
                        (unsigned long long)(now2 - idle_ref));
                drop_peer(t, i, now2, "choking us");
                continue;
            }
        }
        uint64_t req_timeout = p->last_piece_ms ? REQUEST_TIMEOUT_MS
                                                : FIRST_BLOCK_TIMEOUT_MS;
        int expired = peer_expire_requests(p, now2, req_timeout,
                                           clear_request, t);
        if (expired > 0) {
            t->telemetry_expired_requests += (uint32_t)expired;
            p->telemetry_expired_requests += (uint32_t)expired;
            uint64_t cooldown = request_expiry_penalty(t, p, now2);
            int graced = cooldown == 0;
            if (cooldown)
                p->request_cooldown_until_ms = now2 + cooldown;
            telemetry_log("peer", t->telemetry_tag,
                "event=request_timeout expired=%d strikes=%u "
                "cooldown_ms=%llu pipeline=%d graced=%d",
                expired, p->timeout_strikes,
                (unsigned long long)cooldown, p->pipeline_len, graced);

            uint64_t progress_ms = p->last_piece_ms
                                 ? p->last_piece_ms : p->connect_time_ms;
            if (p->timeout_strikes >= TIMEOUT_DISCONNECT_STRIKES &&
                progress_ms <= now2 &&
                now2 - progress_ms >= TIMEOUT_DISCONNECT_IDLE_MS) {
                log_msg("[torrent] peer dropped after %u request "
                        "timeout strikes\n", p->timeout_strikes);
                drop_peer(t, i, now2, "request timeouts");
                continue;
            }
        }
        /* Guard against unsigned underflow: only check if last_recv_ms <= now2 */
        if (p->last_recv_ms <= now2 && now2 - p->last_recv_ms > PEER_TIMEOUT_MS) {
            log_msg("[torrent] peer timeout\n");
            drop_peer(t, i, now2, "silent");
        }
    }

    upload_tick(t, now2);
    /* Hedging runs before refill so old critical blocks get first choice.
       Gated during startup verification: unchecked pieces look empty to the
       picker but may already be valid on disk. */
    if (!t->startup_verifying && !t->upload_only) {
        schedule_hedged_requests(t, now2);
        schedule_all_peers(t, now2);
    }
    if (!t->startup_verifying) {
        send_keepalives(t, now2);
        flush_pex(t, now2);
    }

    return t->upload_only ? 1 : check_completion(t);
}

void torrent_enter_upload_only(torrent_t *t) {
    t->upload_only = 1;
    t->upload_enabled = 1;
    /* Its announces count as a seed's from now on; no "completed". */
    t->tracker_completed_event_sent = 1;
    t->speed_bps = 0;
    t->pm->request_allowed = NULL;
    t->pm->request_allowed_user = NULL;
    count_available(t);
    for (int i = 0; i < MAX_ACTIVE_PEERS; ++i) {
        peer_t *p = t->peers[i];
        if (!p) continue;
        while (p->pipeline_len) {
            block_req_t req = p->pipeline[p->pipeline_len - 1];
            clear_request(t, &req);
            if (!peer_cancel_block(p, (uint32_t)req.index, (uint32_t)req.offset,
                                   (uint32_t)req.length)) {
                clear_peer_requests(t, p);
                break;
            }
        }
        p->upload_only = 1;
        if (p->state == PS_ACTIVE) {
            peer_set_interested(p, 0);
            if (p->supports_ext) peer_send_ext_handshake(p, t->listen_port);
        }
    }
}

uint16_t torrent_listen_port(const torrent_t *t) {
    return t && t->listen_fd != INVALID_SOCK ? t->listen_port : 0;
}

void torrent_network_reset(torrent_t *t) {
    if (t)
        atomic_store(&t->network_reset, NET_RESET_RESUME);
}

void torrent_debug_tick_gap(torrent_t *t, uint32_t ms) {
    if (t && t->last_tick_ms)
        t->last_tick_ms = t->last_tick_ms > ms ? t->last_tick_ms - ms : 1;
}

void torrent_debug_break_sockets(torrent_t *t) {
    if (!t)
        return;
    /* Closed under the engine, the numbers left behind: what a sleep does.
       A number no socket can have, so nothing new takes it meanwhile. */
    const socket_t gone = 0x7FFFFFF0;
    if (t->utp_fd != INVALID_SOCK) {
        net_close(t->utp_fd);
        t->utp_fd = gone;
    }
    if (t->listen_fd != INVALID_SOCK) {
        net_close(t->listen_fd);
        t->listen_fd = gone;
    }
}

int torrent_disk_full(const torrent_t *t) {
    return t && t->store && storage_no_space(t->store);
}

const char *torrent_last_error(const torrent_t *t) {
    return t && t->error[0] ? t->error : "";
}

uint32_t torrent_copy_have_bitfield(torrent_t *t, uint8_t *out,
                                    uint32_t out_len) {
    if (!t || !t->pm)
        return 0;
    /* Finish and apply in-flight background hashes so a verified piece is
       never dropped from the snapshot at pause/teardown. */
    piece_mgr_hash_flush(t->pm);
    if (t->startup_verifying)
        return 0;
    uint32_t need = (t->pm->num_pieces + 7) / 8;
    if (!out)
        return need;
    if (out_len < need)
        return 0;
    /* Equinox: the pieces the bitfield claims must be on disk before the
       caller saves it. A flush alone left them in the OS cache, so a crash
       or power loss kept the saved bit over bytes that never landed (piece 0
       failed its final hash on a resume). No sync, no snapshot. */
    /* The sync holds every engine of the worker while it lasts: a slow one
       is logged. */
    uint64_t sync_at = now_ms();
    if (t->store && !storage_sync(t->store)) {
        log_msg("[torrent] checkpoint skipped: the files could not be synced (%s)\n",
                strerror(errno));
        return 0;
    }
    uint64_t sync_ms = now_ms() - sync_at;
    if (sync_ms > 100)
        log_msg("[torrent] checkpoint sync took %llu ms\n",
                (unsigned long long)sync_ms);
    memcpy(out, t->pm->have_bf, need);
    return need;
}

void torrent_stat(const torrent_t *t, torrent_stat_t *s) {
    memset(s, 0, sizeof(*s));
    s->num_pieces_done = t->pm->num_done;
    s->num_pieces      = t->pm->num_pieces;
    s->num_peers       = (uint32_t)t->num_peers;
    for (int i = 0; i < MAX_ACTIVE_PEERS; i++) {
        if (t->peers[i] && t->peers[i]->state == PS_ACTIVE)
            s->num_active_peers++;
    }
    s->downloaded = t->downloaded;
    s->total_bytes = (uint64_t)t->mi.total_length;
    s->completed_bytes = t->pm->completed_bytes;
    s->skipped_bytes = t->skipped_bytes;
    s->speed_bps  = t->speed_bps;
    s->last_payload_ms = t->last_payload_ms;
    s->uploaded = t->uploaded;
    s->upload_bps = t->upload_bps;
    s->seed_cache_bytes = t->seed_cache
        ? (uint64_t)t->seed_cache->slots * (uint64_t)t->mi.piece_length : 0;
    s->available_pieces = t->available_pieces;
    s->num_pieces_verified = t->startup_verifying
                           ? t->startup_verify_index
                           : t->final_verify_index;
    s->verifying = t->startup_verifying || t->final_verifying;
    s->complete = t->final_verifying &&
                  t->final_verify_index == t->pm->num_pieces &&
                  t->pm->num_done == t->pm->num_pieces;
}
