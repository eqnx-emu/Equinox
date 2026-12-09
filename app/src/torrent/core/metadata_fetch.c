/* Equinox. See metadata_fetch.h. */
#include "metadata_fetch.h"

#include "bencode.h"
#include "client_identity.h"
#include "dht.h"
#include "net.h"
#include "sha1.h"
#include "torrent.h"
#include "tracker.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A peer gets CONNECT_MS to connect, then HELLO_MS for the BitTorrent and
   extension handshakes, then BLOCK_MS for each block of the dictionary;
   PEER_BUDGET_MS to get there, and again for the dictionary from its turn.
   Up to `slots` peers at once (MAX_SLOTS), and at most MAX_FETCHING of them
   download the dictionary: the others wait their turn, until the fetch's own
   deadline, with their handshake done. */
#define CONNECT_MS         3000
#define HELLO_MS           3000
#define BLOCK_MS           5000
#define PEER_BUDGET_MS     20000
#define ROUND_PAUSE_MS     3000
#define MAX_KNOWN_PEERS    64
#define MAX_SLOTS          METADATA_MAX_SLOTS
#define MAX_FETCHING       2
#define BLOCKS_IN_FLIGHT   4
#define METADATA_BLOCK     (16 * 1024)
#define MAX_FRAME          (METADATA_BLOCK + 1024)
#define MAX_SKIPPED        (4 * 1024 * 1024)
#define IN_MAX             (4 + 2 + MAX_FRAME) /* length, type, extension id, payload */
#define OUT_MAX            512
#define MSG_EXTENDED       20
/* The id peers address our ut_metadata messages with. */
#define LOCAL_UT_METADATA  1

typedef struct {
    metadata_cancel_cb cancel;
    void *cancel_user;
    uint64_t deadline; /* of the whole fetch */
    int cancelled;
} fetch_t;

static int stopped(fetch_t *f) {
    if (!f->cancelled && f->cancel && f->cancel(f->cancel_user)) f->cancelled = 1;
    return f->cancelled || now_ms() >= f->deadline;
}

static int tracker_stop(void *user) { return stopped((fetch_t *)user); }

typedef enum { SLOT_FREE, SLOT_CONNECT, SLOT_HELLO, SLOT_EXT, SLOT_PIECES } slot_state_t;

typedef enum {
    PEER_GOING,
    PEER_GOT_IT,
    PEER_UNREACHABLE,
    PEER_NO_METADATA,
    PEER_WRONG_HASH,
    PEER_FAILED,
} peer_result_t;

/* How a peer's turn ended, for the log: the engine's [dial] names where
   they mean the same. */
typedef enum {
    MF_NONE = 0,
    MF_CONNECT_TIMEOUT,
    MF_REFUSED,
    MF_CONNECT_ERROR,
    MF_NO_SOCKET,
    MF_BT_BAD,
    MF_BT_CLOSED,
    MF_BT_TIMEOUT,
    MF_WRONG_HASH,
    MF_NO_EXT,
    MF_NO_UT_METADATA,
    MF_EXT_CLOSED,
    MF_EXT_TIMEOUT,
    MF_REJECTED,
    MF_BLOCK_CLOSED,
    MF_BLOCK_TIMEOUT,
    MF_BAD_DICT,
    MF_OTHER,
    MF_STOPPED,
    MF_GOT_IT,
    MF_REASONS
} mf_reason_t;

static const char *const g_mf_names[MF_REASONS] = {
    "-",          "connect_timeout", "refused",     "connect_error",
    "no_socket",  "bt_bad",          "bt_closed",   "bt_timeout",
    "wrong_hash", "no_ext",          "no_ut_metadata", "ext_closed",
    "ext_timeout", "rejected",       "block_closed", "block_timeout",
    "bad_dict",   "other",           "stopped",     "got_it"};

typedef struct {
    slot_state_t state;
    socket_t fd;
    uint64_t opened; /* for the log */
    int why, err;    /* mf_reason_t when known; the socket error */
    char tag[9];     /* the peer, for the log */
    uint32_t peer;   /* in the known list */
    uint64_t budget; /* the end of its PEER_BUDGET_MS */
    uint64_t until;  /* the end of the step it is in */
    int shaken;      /* its BitTorrent handshake came */
    uint8_t in[IN_MAX];
    size_t in_len;
    uint32_t skip; /* bytes of a message not for us still to drop */
    uint8_t out[OUT_MAX];
    size_t out_len;
    int64_t ext, size; /* its ut_metadata id; metadata_size */
    uint8_t *data, *have;
    uint32_t blocks, next, in_flight, got;
} slot_t;

typedef struct {
    fetch_t f;
    const magnet_t *magnet;
    const uint8_t *peer_id;
    metadata_stats_t *stats;
    const uint8_t *tried; /* attempts per known peer: 1 is the first */
    uint64_t began;
    uint32_t fetching; /* slots in SLOT_PIECES */
    uint8_t *info;     /* the dictionary that came */
    size_t info_len;
    char hash[9];      /* for the log */
    uint32_t reasons[MF_REASONS];
} run_t;

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t sooner(uint64_t a, uint64_t b) { return a < b ? a : b; }

static int queue_out(slot_t *s, const void *data, size_t len) {
    if (s->out_len + len > OUT_MAX) return 0;
    memcpy(s->out + s->out_len, data, len);
    s->out_len += len;
    return 1;
}

static int queue_extended(slot_t *s, uint8_t id, const char *body) {
    const size_t body_len = strlen(body);
    const uint32_t len = (uint32_t)body_len + 2;
    const uint8_t head[6] = {(uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8),
                             (uint8_t)len, MSG_EXTENDED, id};
    if (s->out_len + sizeof(head) + body_len > OUT_MAX) return 0;
    return queue_out(s, head, sizeof(head)) && queue_out(s, body, body_len);
}

/* As much as the socket takes now. */
static int flush_out(slot_t *s) {
    if (!s->out_len) return 1;
    const ssize_t n = net_send(s->fd, s->out, s->out_len);
    if (n < 0) return 0;
    memmove(s->out, s->out + n, s->out_len - (size_t)n);
    s->out_len -= (size_t)n;
    return 1;
}

static void slot_close(run_t *r, slot_t *s) {
    if (s->fd != INVALID_SOCK) net_close(s->fd);
    if (s->state == SLOT_PIECES) r->fetching--;
    free(s->data);
    free(s->have);
    memset(s, 0, sizeof(*s));
    s->fd = INVALID_SOCK;
}

static const char *step_of(const slot_t *s) {
    switch (s->state) {
    case SLOT_CONNECT: return "connect";
    case SLOT_HELLO:   return s->shaken ? "ext" : "bt";
    case SLOT_EXT:     return "wait";
    case SLOT_PIECES:  return "pieces";
    default:           return "-";
    }
}

/* A peer that closed or reset, or that ran out of time, at its step. */
static int closed_reason(const slot_t *s) {
    if (s->state == SLOT_HELLO) return s->shaken ? MF_EXT_CLOSED : MF_BT_CLOSED;
    if (s->state == SLOT_PIECES) return MF_BLOCK_CLOSED;
    return MF_OTHER;
}

static int timeout_reason(const slot_t *s) {
    switch (s->state) {
    case SLOT_CONNECT: return MF_CONNECT_TIMEOUT;
    case SLOT_HELLO:   return s->shaken ? MF_EXT_TIMEOUT : MF_BT_TIMEOUT;
    case SLOT_PIECES:  return MF_BLOCK_TIMEOUT;
    default:           return MF_STOPPED;
    }
}

/* Logs and counts how the peer's turn ended; the first reason set wins. */
static void slot_end(run_t *r, slot_t *s, int why) {
    if (!s->why) s->why = why ? why : MF_OTHER;
    r->reasons[s->why]++;
    const uint64_t now = now_ms();
    log_msg("[metadata] hash=%s peer=%s result=%s step=%s ms=%llu err=%d try=%u\n",
            r->hash, s->tag, g_mf_names[s->why], step_of(s),
            (unsigned long long)(now > s->opened ? now - s->opened : 0), s->err,
            r->tried ? (unsigned)r->tried[s->peer] : 0u);
}

/* What its failure was, from how far it got. */
static peer_result_t failure_of(const slot_t *s) {
    if (!s->shaken) return PEER_UNREACHABLE;
    return s->state == SLOT_HELLO ? PEER_NO_METADATA : PEER_FAILED;
}

static int dict_int(const be_node_t *dict, const char *key, int64_t *value) {
    be_node_t node;
    if (!be_dict_get(dict->buf, dict->buf + dict->raw_len, key, strlen(key), &node) ||
        node.type != BE_INT)
        return 0;
    *value = node.ival;
    return 1;
}

static int request_blocks(slot_t *s) {
    char body[64];
    while (s->in_flight < BLOCKS_IN_FLIGHT && s->next < s->blocks) {
        snprintf(body, sizeof(body), "d8:msg_typei0e5:piecei%uee", s->next);
        if (!queue_extended(s, (uint8_t)s->ext, body)) return 0;
        s->next++;
        s->in_flight++;
    }
    return 1;
}

/* Its turn to download the dictionary, when one of the MAX_FETCHING is free. */
static int start_pieces(run_t *r, slot_t *s) {
    if (s->state != SLOT_EXT || r->fetching >= MAX_FETCHING) return 1;
    s->blocks = (uint32_t)((s->size + METADATA_BLOCK - 1) / METADATA_BLOCK);
    s->data = malloc((size_t)s->size);
    s->have = calloc(s->blocks, 1);
    if (!s->data || !s->have) return 0;
    s->state = SLOT_PIECES;
    r->fetching++;
    /* Its time starts now, not counting the wait for its turn. */
    const uint64_t now = now_ms();
    s->budget = now + PEER_BUDGET_MS;
    s->until = now + BLOCK_MS;
    return request_blocks(s);
}

static peer_result_t on_extended(run_t *r, slot_t *s, uint8_t id, const uint8_t *payload, size_t len) {
    const char *cursor = (const char *)payload;
    const char *end = (const char *)payload + len;
    if (id == 0) {
        /* Its extension handshake: its id for ut_metadata and the size. */
        if (s->state != SLOT_HELLO) return PEER_GOING;
        be_node_t root, map;
        int64_t ext = 0, size = 0;
        if (!be_decode(&cursor, end, &root) || root.type != BE_DICT ||
            !be_dict_get(root.buf, root.buf + root.raw_len, "m", 1, &map) || map.type != BE_DICT ||
            !dict_int(&map, "ut_metadata", &ext) || ext <= 0 || ext > 255 ||
            !dict_int(&root, "metadata_size", &size) || size <= 0 || size > METADATA_MAX_SIZE) {
            s->why = MF_NO_UT_METADATA;
            return PEER_NO_METADATA;
        }
        s->ext = ext;
        s->size = size;
        s->state = SLOT_EXT;
        s->until = r->f.deadline; /* its turn may take a while: its 20 s start with it */
        if (r->tried[s->peer] == 1) r->stats->peers_ut_metadata++;
        return start_pieces(r, s) ? PEER_GOING : PEER_FAILED;
    }
    if (id != LOCAL_UT_METADATA || s->state != SLOT_PIECES) return PEER_GOING;
    be_node_t header;
    int64_t type = -1, piece = -1;
    if (!be_decode(&cursor, end, &header) || header.type != BE_DICT || !dict_int(&header, "msg_type", &type) ||
        !dict_int(&header, "piece", &piece))
        return PEER_FAILED;
    if (type == 2) { /* rejected */
        s->why = MF_REJECTED;
        return PEER_FAILED;
    }
    if (type != 1 || piece < 0 || piece >= (int64_t)s->next || s->have[piece]) return PEER_GOING;
    const size_t offset = (size_t)piece * METADATA_BLOCK;
    const size_t expected = (size_t)s->size - offset < METADATA_BLOCK ? (size_t)s->size - offset : METADATA_BLOCK;
    if ((size_t)(end - cursor) != expected) return PEER_FAILED;
    memcpy(s->data + offset, cursor, expected);
    s->have[piece] = 1;
    s->got++;
    s->in_flight--;
    const uint64_t now = now_ms();
    if (!r->stats->first_block_ms) r->stats->first_block_ms = now > r->began ? (uint32_t)(now - r->began) : 1;
    s->until = sooner(now + BLOCK_MS, s->budget);
    if (s->got < s->blocks) return request_blocks(s) ? PEER_GOING : PEER_FAILED;

    uint8_t digest[20];
    sha1(s->data, (size_t)s->size, digest);
    const char *dict_at = (const char *)s->data;
    be_node_t dict;
    if (memcmp(digest, r->magnet->info_hash, 20) != 0 ||
        !be_decode(&dict_at, (const char *)s->data + s->size, &dict) || dict.type != BE_DICT ||
        dict.raw_len != (size_t)s->size) {
        s->why = MF_BAD_DICT;
        return PEER_WRONG_HASH;
    }
    r->info = s->data;
    r->info_len = (size_t)s->size;
    s->data = NULL;
    return PEER_GOT_IT;
}

/* The messages in its buffer, whole ones only; the rest waits for more. */
static peer_result_t parse_in(run_t *r, slot_t *s) {
    size_t at = 0;
    peer_result_t result = PEER_GOING;
    while (result == PEER_GOING) {
        const size_t left = s->in_len - at;
        const uint8_t *p = s->in + at;
        if (!s->shaken) {
            if (left < 68) break;
            if (p[0] != 19 || memcmp(p + 1, "BitTorrent protocol", 19) != 0 ||
                memcmp(p + 28, r->magnet->info_hash, 20) != 0) {
                s->why = p[0] == 19 && memcmp(p + 1, "BitTorrent protocol", 19) == 0
                       ? MF_WRONG_HASH : MF_BT_BAD;
                result = PEER_UNREACHABLE;
                break;
            }
            s->shaken = 1;
            at += 68;
            if (r->tried[s->peer] == 1) r->stats->peers_connected++;
            if (!(p[25] & 0x10)) {
                s->why = MF_NO_EXT;
                result = PEER_NO_METADATA;
                break;
            }
            char body[160];
            snprintf(body, sizeof(body), "d1:md11:ut_metadatai%dee1:v%d:%se", LOCAL_UT_METADATA,
                     (int)strlen(TORRENT_USER_AGENT), TORRENT_USER_AGENT);
            if (!queue_extended(s, 0, body)) result = PEER_FAILED;
            continue;
        }
        if (s->skip) {
            const size_t drop = left < s->skip ? left : s->skip;
            s->skip -= (uint32_t)drop;
            at += drop;
            if (s->skip) break;
            continue;
        }
        if (left < 4) break;
        const uint32_t size = be32(p);
        if (size == 0) { /* keep-alive */
            at += 4;
            continue;
        }
        if (left < 5) break;
        if (p[4] != MSG_EXTENDED || size < 2 || size - 2 > MAX_FRAME) {
            /* Not for us (a bitfield may be large): dropped as it comes. */
            if (size > MAX_SKIPPED) {
                result = PEER_FAILED;
                break;
            }
            s->skip = size;
            at += 4;
            continue;
        }
        if (left < 4 + (size_t)size) break;
        result = on_extended(r, s, p[5], p + 6, size - 2);
        at += 4 + (size_t)size;
    }
    memmove(s->in, s->in + at, s->in_len - at);
    s->in_len -= at;
    return result;
}

static peer_result_t read_slot(run_t *r, slot_t *s) {
    for (;;) {
        const int n = net_recv(s->fd, s->in + s->in_len, IN_MAX - s->in_len);
        if (n == 0) {
            if (!s->why) s->why = closed_reason(s);
            return failure_of(s);
        }
        if (n < 0) {
            if (net_would_block()) return PEER_GOING;
            if (!s->why) {
                s->why = closed_reason(s);
                s->err = net_last_error();
            }
            return failure_of(s);
        }
        s->in_len += (size_t)n;
        const peer_result_t result = parse_in(r, s);
        if (result != PEER_GOING) return result;
    }
}

static void slot_open(run_t *r, slot_t *s, const uint8_t compact[6], uint32_t peer) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    memcpy(&addr.sin_addr.s_addr, compact, 4);
    memcpy(&addr.sin_port, compact + 4, 2);
    peer_tag(s->tag, addr.sin_addr.s_addr, addr.sin_port);
    s->peer = peer;
    s->opened = now_ms();
    const socket_t fd = net_tcp_connect(&addr);
    if (fd == INVALID_SOCK) {
        s->err = net_last_error();
        slot_end(r, s, MF_NO_SOCKET);
        memset(s, 0, sizeof(*s));
        s->fd = INVALID_SOCK;
        return;
    }
    const uint64_t now = s->opened;
    s->fd = fd;
    s->peer = peer;
    s->state = SLOT_CONNECT;
    s->budget = now + PEER_BUDGET_MS;
    s->until = sooner(now + CONNECT_MS, s->budget);
}

/* Connected: our handshake goes. */
static peer_result_t on_connected(run_t *r, slot_t *s) {
    const int err = net_socket_error(s->fd);
    if (err != 0) {
        s->why = net_refused(err) ? MF_REFUSED : MF_CONNECT_ERROR;
        s->err = err;
        return PEER_UNREACHABLE;
    }
    uint8_t hs[68];
    memset(hs, 0, sizeof(hs));
    hs[0] = 19;
    memcpy(hs + 1, "BitTorrent protocol", 19);
    hs[25] = 0x10; /* the extension protocol */
    memcpy(hs + 28, r->magnet->info_hash, 20);
    memcpy(hs + 48, r->peer_id, 20);
    if (!queue_out(s, hs, sizeof(hs))) return PEER_FAILED;
    s->state = SLOT_HELLO;
    s->until = sooner(now_ms() + HELLO_MS, s->budget);
    return PEER_GOING;
}

/* Counts it and lets the slot go. */
static void slot_done(run_t *r, slot_t *s, peer_result_t result, uint8_t *tried) {
    if (result == PEER_NO_METADATA && tried[s->peer] == 1) r->stats->peers_no_metadata++;
    if (result == PEER_WRONG_HASH) {
        r->stats->hash_mismatches++;
        tried[s->peer] = 2; /* not asked again */
    }
    slot_end(r, s, MF_OTHER);
    slot_close(r, s);
}

uint8_t *metadata_build_torrent(const magnet_t *magnet, const uint8_t *info, size_t info_len,
                                size_t *torrent_len) {
    size_t room = info_len + 64;
    for (uint32_t i = 0; i < magnet->num_trackers; i++) room += 2 * strlen(magnet->trackers[i]) + 32;
    uint8_t *out = malloc(room);
    if (!out) return NULL;
    size_t at = 0;
    out[at++] = 'd';
    if (magnet->num_trackers > 0) {
        at += (size_t)snprintf((char *)out + at, room - at, "8:announce%u:%s13:announce-listl",
                               (unsigned)strlen(magnet->trackers[0]), magnet->trackers[0]);
        for (uint32_t i = 0; i < magnet->num_trackers; i++)
            at += (size_t)snprintf((char *)out + at, room - at, "l%u:%se",
                                   (unsigned)strlen(magnet->trackers[i]), magnet->trackers[i]);
        out[at++] = 'e';
    }
    memcpy(out + at, "4:info", 6);
    at += 6;
    memcpy(out + at, info, info_len);
    at += info_len;
    out[at++] = 'e';
    *torrent_len = at;
    return out;
}

static uint32_t add_peers(uint8_t *known, uint32_t count, const uint8_t *compact, uint32_t n);

/* Equinox: the peers the DHT found since the last call, each once. */
static uint32_t take_dht(dht_session_t *dht, uint8_t *known, uint32_t count,
                         metadata_stats_t *stats) {
    if (!dht) return count;
    uint8_t found[32][6];
    const int n = dht_session_poll(dht, found, 32);
    if (n <= 0) return count;
    const uint32_t before = count;
    count = add_peers(known, count, found[0], (uint32_t)n);
    stats->dht_peers += count - before;
    for (uint32_t i = before; i < count; i++) {
        const uint8_t *a = known + i * 6;
        log_msg("[metadata] peer %u.%u.%u.%u:%u from dht\n", a[0], a[1], a[2], a[3],
                (unsigned)((a[4] << 8) | a[5]));
    }
    return count;
}

static uint32_t add_peers(uint8_t *known, uint32_t count, const uint8_t *compact, uint32_t n) {
    for (uint32_t i = 0; i < n && count < MAX_KNOWN_PEERS; i++) {
        const uint8_t *peer = compact + i * 6;
        uint32_t ip;
        uint16_t port;
        memcpy(&ip, peer, 4);
        memcpy(&port, peer + 4, 2);
        if (!torrent_peer_allowed(ip, port)) continue;
        int there = 0;
        for (uint32_t k = 0; k < count && !there; k++) there = memcmp(known + k * 6, peer, 6) == 0;
        if (!there) memcpy(known + 6 * count++, peer, 6);
    }
    return count;
}

metadata_result_t metadata_fetch(const magnet_t *magnet, const uint8_t peer_id[20],
                                 uint32_t timeout_ms, uint32_t slots, metadata_cancel_cb cancel,
                                 void *cancel_user, uint8_t **torrent, size_t *torrent_len,
                                 metadata_stats_t *stats) {
    metadata_stats_t local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));
    *torrent = NULL;
    *torrent_len = 0;
    if (slots == 0 || slots > MAX_SLOTS) slots = MAX_SLOTS;

    run_t r;
    memset(&r, 0, sizeof(r));
    r.f.cancel = cancel;
    r.f.cancel_user = cancel_user;
    r.began = now_ms();
    r.f.deadline = r.began + timeout_ms;
    r.magnet = magnet;
    r.peer_id = peer_id;
    r.stats = stats;
    hash8(r.hash, magnet->info_hash);

    net_init();
    metainfo_t *mi = calloc(1, sizeof(*mi)); /* for the announce: hash and trackers */
    uint8_t *known = malloc(MAX_KNOWN_PEERS * 6);
    uint8_t *tried = calloc(MAX_KNOWN_PEERS, 1);
    uint8_t *found = malloc(MAX_KNOWN_PEERS * 6);
    slot_t *slot = calloc(slots, sizeof(*slot));
    struct pollfd *pfds = calloc(slots, sizeof(*pfds));
    uint32_t *pfd_slot = calloc(slots, sizeof(*pfd_slot));
    /* A lookup on the shared DHT, without announce: the link has no port of
       ours to give. NULL when the engine cannot start: trackers only. */
    dht_session_t *dht = dht_attach(magnet->info_hash, 0);
    metadata_result_t result = METADATA_NO_MEMORY;
    if (!mi || !known || !tried || !found || !slot || !pfds || !pfd_slot) goto out;
    for (uint32_t k = 0; k < slots; k++) slot[k].fd = INVALID_SOCK;
    r.tried = tried;
    memcpy(mi->info_hash, magnet->info_hash, 20);
    mi->num_trackers = magnet->num_trackers;
    memcpy(mi->trackers, magnet->trackers, sizeof(mi->trackers));

    uint32_t count = 0;
    uint64_t pause = 0; /* the end of the pause between rounds */
    /* more: the pause ended early for new DHT peers. They are asked in the
       same round, without announcing to the trackers again before the pause
       is over and without a second try for the peers that failed. */
    int more = 0;
    for (uint32_t round = 1;;) {
        if (!more) count = add_peers(known, count, magnet->peers, magnet->num_peers);
        if (!more && mi->num_trackers > 0 && !stopped(&r.f)) {
            /* left is unknown before the metadata: any non-zero value. */
            const uint32_t n = tracker_announce_stats(mi, peer_id, 6881, 0, 1, 0, found,
                                                      MAX_KNOWN_PEERS, TRACKER_EVENT_NONE,
                                                      tracker_stop, &r.f, &stats->swarm);
            const uint32_t before = count;
            count = add_peers(known, count, found, n);
            stats->tracker_peers += count - before; /* new ones, each once */
        }
        stats->peers_found = count;

        /* Each peer once a round, twice at most; up to `slots` at once. */
        uint32_t next = 0;
        while (!stopped(&r.f)) {
            count = take_dht(dht, known, count, stats);
            stats->peers_found = count;
            for (uint32_t k = 0; k < slots; k++) {
                while (slot[k].state == SLOT_FREE && next < count) {
                    const uint32_t i = next++;
                    if (tried[i] >= round || tried[i] >= 2) continue;
                    tried[i]++;
                    if (tried[i] == 1) stats->peers_tried++;
                    slot_open(&r, &slot[k], known + i * 6, i);
                }
            }
            uint32_t n = 0;
            for (uint32_t k = 0; k < slots; k++) {
                if (slot[k].state == SLOT_FREE) continue;
                pfds[n].fd = slot[k].fd;
                pfds[n].events = slot[k].state == SLOT_CONNECT ? POLLOUT
                                 : (short)(POLLIN | (slot[k].out_len ? POLLOUT : 0));
                pfds[n].revents = 0;
                pfd_slot[n++] = k;
            }
            if (n == 0) break; /* every peer of the round asked */
            if (poll(pfds, n, 100) < 0)
                for (uint32_t j = 0; j < n; j++) pfds[j].revents = 0;
            const uint64_t now = now_ms();
            for (uint32_t j = 0; j < n; j++) {
                slot_t *s = &slot[pfd_slot[j]];
                const short ev = pfds[j].revents;
                peer_result_t peer = PEER_GOING;
                if (s->state == SLOT_CONNECT) {
                    if (ev & POLLOUT) {
                        peer = on_connected(&r, s);
                    } else if (ev & (POLLERR | POLLHUP)) {
                        s->err = net_socket_error(s->fd);
                        s->why = net_refused(s->err) ? MF_REFUSED : MF_CONNECT_ERROR;
                        peer = PEER_UNREACHABLE;
                    }
                } else if (ev & (POLLIN | POLLERR | POLLHUP)) {
                    peer = read_slot(&r, s);
                }
                if (peer == PEER_GOING && !flush_out(s)) {
                    if (!s->why) {
                        s->why = closed_reason(s);
                        s->err = net_last_error();
                    }
                    peer = failure_of(s);
                }
                if (peer == PEER_GOING && now >= s->until) {
                    if (!s->why) s->why = timeout_reason(s);
                    peer = failure_of(s);
                }
                if (peer == PEER_GOT_IT) {
                    slot_end(&r, s, MF_GOT_IT);
                    *torrent = metadata_build_torrent(magnet, r.info, r.info_len, torrent_len);
                    result = *torrent ? METADATA_OK : METADATA_NO_MEMORY;
                    goto out;
                }
                if (peer != PEER_GOING) slot_done(&r, s, peer, tried);
            }
            /* One that finished may let one waiting download the dictionary. */
            for (uint32_t k = 0; k < slots; k++)
                if (slot[k].state == SLOT_EXT && (!start_pieces(&r, &slot[k]) || !flush_out(&slot[k])))
                    slot_done(&r, &slot[k], PEER_FAILED, tried);
        }
        for (uint32_t k = 0; k < slots; k++)
            if (slot[k].state != SLOT_FREE) {
                slot_end(&r, &slot[k], MF_STOPPED);
                slot_close(&r, &slot[k]);
            }

        /* Nobody had it: a pause, then the sources again until the deadline. */
        if (!more) pause = now_ms() + ROUND_PAUSE_MS;
        more = 0;
        while (!stopped(&r.f) && now_ms() < pause) {
            /* New peers from the DHT end the pause: they were not asked yet. */
            const uint32_t before = count;
            count = take_dht(dht, known, count, stats);
            stats->peers_found = count;
            if (count != before) {
                more = 1;
                break;
            }
#ifdef _WIN32
            Sleep(50);
#else
            struct pollfd none;
            memset(&none, 0, sizeof(none));
            none.fd = INVALID_SOCK;
            poll(&none, 0, 50);
#endif
        }
        if (stopped(&r.f)) break;
        if (!more) round++;
    }
    result = r.f.cancelled ? METADATA_CANCELLED : count == 0 ? METADATA_NO_PEERS : METADATA_NO_ANSWER;

out:
    dht_detach(dht);
    if (slot)
        for (uint32_t k = 0; k < slots; k++)
            if (slot[k].state != SLOT_FREE) {
                if (!slot[k].why) slot_end(&r, &slot[k], MF_STOPPED);
                slot_close(&r, &slot[k]);
            }
    stats->took_ms = (uint32_t)(now_ms() - r.began);
    /* A first block in the start's millisecond counts as 1 ms. */
    if (stats->took_ms < stats->first_block_ms) stats->took_ms = stats->first_block_ms;
    {
        char fails[512];
        size_t at = 0;
        fails[0] = 0;
        for (int k = 1; k < MF_REASONS && at < sizeof(fails); k++)
            if (r.reasons[k])
                at += (size_t)snprintf(fails + at, sizeof(fails) - at, " %s=%u", g_mf_names[k],
                                       r.reasons[k]);
        log_msg("[metadata] summary hash=%s result=%d ms=%u found=%u tried=%u connected=%u "
                "ut_metadata=%u |%s\n", r.hash, (int)result, stats->took_ms, stats->peers_found,
                stats->peers_tried, stats->peers_connected, stats->peers_ut_metadata,
                fails[0] ? fails : " none");
    }
    free(r.info);
    free(mi);
    free(known);
    free(tried);
    free(found);
    free(slot);
    free(pfds);
    free(pfd_slot);
    return result;
}
