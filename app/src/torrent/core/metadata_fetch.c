/* Equinox. See metadata_fetch.h. */
#include "metadata_fetch.h"

#include "bencode.h"
#include "client_identity.h"
#include "net.h"
#include "sha1.h"
#include "torrent.h"
#include "tracker.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IO_TIMEOUT_MS      5000
#define PEER_BUDGET_MS     20000
#define ROUND_PAUSE_MS     3000
#define MAX_KNOWN_PEERS    64
#define METADATA_BLOCK     (16 * 1024)
#define MAX_FRAME          (METADATA_BLOCK + 1024)
#define FRAMES_PER_ANSWER  64
#define MSG_EXTENDED       20
/* The id peers address our ut_metadata messages with. */
#define LOCAL_UT_METADATA  1

typedef struct {
    metadata_cancel_cb cancel;
    void *cancel_user;
    uint64_t deadline;      /* of the whole fetch */
    uint64_t peer_deadline; /* of the peer in hand */
    int cancelled;
} fetch_t;

static int stopped(fetch_t *f) {
    if (!f->cancelled && f->cancel && f->cancel(f->cancel_user)) f->cancelled = 1;
    return f->cancelled || now_ms() >= f->deadline;
}

static int tracker_stop(void *user) { return stopped((fetch_t *)user); }

/* 1 when fd is ready for events before timeout_ms, the peer's budget or a stop. */
static int wait_fd(fetch_t *f, socket_t fd, short events, int timeout_ms) {
    const uint64_t until = now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        const uint64_t now = now_ms();
        if (stopped(f) || now >= until || now >= f->peer_deadline) return 0;
        struct pollfd pfd;
        memset(&pfd, 0, sizeof(pfd));
        pfd.fd = fd;
        pfd.events = events;
        const int rc = poll(&pfd, 1, 100);
        if (rc < 0) return 0;
        if (rc > 0) return (pfd.revents & (events | POLLERR | POLLHUP)) != 0;
    }
}

static int send_all(fetch_t *f, socket_t fd, const uint8_t *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = net_send(fd, data + sent, len - sent);
        if (n < 0) return 0;
        sent += (size_t)n;
        if (sent < len && !wait_fd(f, fd, POLLOUT, IO_TIMEOUT_MS)) return 0;
    }
    return 1;
}

static int recv_all(fetch_t *f, socket_t fd, uint8_t *data, size_t len) {
    size_t got = 0;
    while (got < len) {
        const int n = net_recv(fd, data + got, len - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0 || !net_would_block()) return 0;
        if (!wait_fd(f, fd, POLLIN, IO_TIMEOUT_MS)) return 0;
    }
    return 1;
}

static int send_extended(fetch_t *f, socket_t fd, uint8_t id, const char *body) {
    uint8_t frame[256];
    const size_t body_len = strlen(body);
    if (body_len + 6 > sizeof(frame)) return 0;
    const uint32_t len = (uint32_t)body_len + 2;
    frame[0] = (uint8_t)(len >> 24);
    frame[1] = (uint8_t)(len >> 16);
    frame[2] = (uint8_t)(len >> 8);
    frame[3] = (uint8_t)len;
    frame[4] = MSG_EXTENDED;
    frame[5] = id;
    memcpy(frame + 6, body, body_len);
    return send_all(f, fd, frame, body_len + 6);
}

/* The next extended message: its extension id in *id, its payload in frame.
   Other messages (bitfield, have, unchoke...) are read and dropped. */
static int recv_extended(fetch_t *f, socket_t fd, uint8_t *frame, uint8_t *id, size_t *len) {
    for (int i = 0; i < FRAMES_PER_ANSWER; i++) {
        uint8_t head[4];
        if (!recv_all(f, fd, head, 4)) return 0;
        uint32_t size = (uint32_t)head[0] << 24 | (uint32_t)head[1] << 16 |
                        (uint32_t)head[2] << 8 | head[3];
        if (size == 0) continue; /* keep-alive */
        uint8_t type;
        if (!recv_all(f, fd, &type, 1)) return 0;
        size--;
        if (type != MSG_EXTENDED || size < 1 || size > MAX_FRAME) {
            /* Not for us: skip it, however long (a bitfield may be large). */
            if (size > 4 * 1024 * 1024) return 0;
            while (size > 0) {
                const size_t part = size < MAX_FRAME ? size : MAX_FRAME;
                if (!recv_all(f, fd, frame, part)) return 0;
                size -= (uint32_t)part;
            }
            continue;
        }
        if (!recv_all(f, fd, id, 1)) return 0;
        size--;
        if (size && !recv_all(f, fd, frame, size)) return 0;
        *len = size;
        return 1;
    }
    return 0;
}

static int dict_int(const be_node_t *dict, const char *key, int64_t *value) {
    be_node_t node;
    if (!be_dict_get(dict->buf, dict->buf + dict->raw_len, key, strlen(key), &node) ||
        node.type != BE_INT)
        return 0;
    *value = node.ival;
    return 1;
}

typedef enum { PEER_GOT_IT, PEER_UNREACHABLE, PEER_NO_METADATA, PEER_WRONG_HASH, PEER_FAILED } peer_result_t;

static peer_result_t fetch_from_peer(fetch_t *f, const magnet_t *magnet,
                                     const uint8_t peer_id[20], const uint8_t compact[6],
                                     uint8_t **info, size_t *info_len, int *connected) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    memcpy(&addr.sin_addr.s_addr, compact, 4);
    memcpy(&addr.sin_port, compact + 4, 2);

    f->peer_deadline = now_ms() + PEER_BUDGET_MS;
    socket_t fd = net_tcp_connect(&addr);
    if (fd == INVALID_SOCK) return PEER_UNREACHABLE;

    peer_result_t result = PEER_UNREACHABLE;
    uint8_t *frame = NULL, *data = NULL, *have = NULL;

    uint8_t hs[68];
    if (!wait_fd(f, fd, POLLOUT, IO_TIMEOUT_MS) || net_socket_error(fd) != 0) goto out;
    memset(hs, 0, sizeof(hs));
    hs[0] = 19;
    memcpy(hs + 1, "BitTorrent protocol", 19);
    hs[25] = 0x10; /* the extension protocol */
    memcpy(hs + 28, magnet->info_hash, 20);
    memcpy(hs + 48, peer_id, 20);
    if (!send_all(f, fd, hs, sizeof(hs)) || !recv_all(f, fd, hs, sizeof(hs)) || hs[0] != 19 ||
        memcmp(hs + 1, "BitTorrent protocol", 19) != 0 ||
        memcmp(hs + 28, magnet->info_hash, 20) != 0)
        goto out;
    *connected = 1;
    result = PEER_NO_METADATA;
    if (!(hs[25] & 0x10)) goto out;

    frame = malloc(MAX_FRAME);
    if (!frame) {
        result = PEER_FAILED;
        goto out;
    }
    char body[160];
    snprintf(body, sizeof(body), "d1:md11:ut_metadatai%dee1:v%d:%se", LOCAL_UT_METADATA,
             (int)strlen(TORRENT_USER_AGENT), TORRENT_USER_AGENT);
    if (!send_extended(f, fd, 0, body)) goto out;

    /* The peer's handshake: its id for ut_metadata and the size of the dictionary. */
    int64_t peer_ext = 0, size = 0;
    for (;;) {
        uint8_t id;
        size_t len;
        if (!recv_extended(f, fd, frame, &id, &len)) goto out;
        if (id != 0) continue;
        const char *cursor = (const char *)frame;
        be_node_t root, map;
        if (!be_decode(&cursor, (const char *)frame + len, &root) || root.type != BE_DICT ||
            !be_dict_get(root.buf, root.buf + root.raw_len, "m", 1, &map) || map.type != BE_DICT ||
            !dict_int(&map, "ut_metadata", &peer_ext) || peer_ext <= 0 || peer_ext > 255 ||
            !dict_int(&root, "metadata_size", &size) || size <= 0 || size > METADATA_MAX_SIZE)
            goto out;
        break;
    }

    result = PEER_FAILED;
    const uint32_t blocks = (uint32_t)((size + METADATA_BLOCK - 1) / METADATA_BLOCK);
    data = malloc((size_t)size);
    have = calloc(blocks, 1);
    if (!data || !have) goto out;
    /* One block at a time: the dictionary is small and the peer may be slow. */
    for (uint32_t block = 0; block < blocks; block++) {
        snprintf(body, sizeof(body), "d8:msg_typei0e5:piecei%ue", block);
        if (!send_extended(f, fd, (uint8_t)peer_ext, body)) goto out;
        while (!have[block]) {
            uint8_t id;
            size_t len;
            if (!recv_extended(f, fd, frame, &id, &len)) goto out;
            if (id != LOCAL_UT_METADATA) continue;
            const char *cursor = (const char *)frame;
            const char *end = (const char *)frame + len;
            be_node_t header;
            int64_t type = -1, piece = -1;
            if (!be_decode(&cursor, end, &header) || header.type != BE_DICT ||
                !dict_int(&header, "msg_type", &type) || !dict_int(&header, "piece", &piece))
                goto out;
            if (type == 2) goto out; /* rejected */
            if (type != 1 || piece != (int64_t)block) continue;
            const size_t offset = (size_t)block * METADATA_BLOCK;
            const size_t expected =
                (size_t)size - offset < METADATA_BLOCK ? (size_t)size - offset : METADATA_BLOCK;
            if ((size_t)(end - cursor) != expected) goto out;
            memcpy(data + offset, cursor, expected);
            have[block] = 1;
        }
    }

    uint8_t digest[20];
    sha1(data, (size_t)size, digest);
    const char *cursor = (const char *)data;
    be_node_t dict;
    if (memcmp(digest, magnet->info_hash, 20) != 0 ||
        !be_decode(&cursor, (const char *)data + size, &dict) || dict.type != BE_DICT ||
        dict.raw_len != (size_t)size) {
        result = PEER_WRONG_HASH;
        goto out;
    }
    *info = data;
    *info_len = (size_t)size;
    data = NULL;
    result = PEER_GOT_IT;

out:
    net_close(fd);
    free(frame);
    free(data);
    free(have);
    return result;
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
                                 uint32_t timeout_ms, metadata_cancel_cb cancel,
                                 void *cancel_user, uint8_t **torrent, size_t *torrent_len,
                                 metadata_stats_t *stats) {
    metadata_stats_t local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));
    *torrent = NULL;
    *torrent_len = 0;

    fetch_t f;
    memset(&f, 0, sizeof(f));
    f.cancel = cancel;
    f.cancel_user = cancel_user;
    f.deadline = now_ms() + timeout_ms;

    net_init();
    metainfo_t *mi = calloc(1, sizeof(*mi)); /* for the announce: hash and trackers */
    uint8_t *known = malloc(MAX_KNOWN_PEERS * 6);
    uint8_t *tried = calloc(MAX_KNOWN_PEERS, 1);
    uint8_t *found = malloc(MAX_KNOWN_PEERS * 6);
    metadata_result_t result = METADATA_NO_MEMORY;
    if (!mi || !known || !tried || !found) goto out;
    memcpy(mi->info_hash, magnet->info_hash, 20);
    mi->num_trackers = magnet->num_trackers;
    memcpy(mi->trackers, magnet->trackers, sizeof(mi->trackers));

    uint32_t count = 0;
    for (;;) {
        count = add_peers(known, count, magnet->peers, magnet->num_peers);
        if (mi->num_trackers > 0 && !stopped(&f)) {
            /* left is unknown before the metadata: any non-zero value. */
            const uint32_t n = tracker_announce_stats(mi, peer_id, 6881, 0, 1, 0, found,
                                                      MAX_KNOWN_PEERS, TRACKER_EVENT_NONE,
                                                      tracker_stop, &f, &stats->swarm);
            const uint32_t before = count;
            count = add_peers(known, count, found, n);
            stats->tracker_peers += count - before; /* new ones, each once */
        }
        stats->peers_found = count;

        for (uint32_t i = 0; i < count && !stopped(&f); i++) {
            if (tried[i] >= 2) continue; /* twice is enough for one peer */
            tried[i]++;
            uint8_t *info = NULL;
            size_t info_len = 0;
            int connected = 0;
            const peer_result_t peer =
                fetch_from_peer(&f, magnet, peer_id, known + i * 6, &info, &info_len, &connected);
            if (connected && tried[i] == 1) stats->peers_connected++;
            if (peer == PEER_NO_METADATA && tried[i] == 1) stats->peers_no_metadata++;
            if (peer == PEER_WRONG_HASH) {
                stats->hash_mismatches++;
                tried[i] = 2;
            }
            if (peer == PEER_GOT_IT) {
                *torrent = metadata_build_torrent(magnet, info, info_len, torrent_len);
                free(info);
                result = *torrent ? METADATA_OK : METADATA_NO_MEMORY;
                goto out;
            }
        }

        /* Nobody had it: a pause, then the sources again until the deadline. */
        const uint64_t pause = now_ms() + ROUND_PAUSE_MS;
        while (!stopped(&f) && now_ms() < pause) {
            struct pollfd none;
            memset(&none, 0, sizeof(none));
            none.fd = INVALID_SOCK;
#ifdef _WIN32
            Sleep(50);
#else
            poll(&none, 0, 50);
#endif
        }
        if (stopped(&f)) break;
    }
    result = f.cancelled ? METADATA_CANCELLED : count == 0 ? METADATA_NO_PEERS : METADATA_NO_ANSWER;

out:
    free(mi);
    free(known);
    free(tried);
    free(found);
    return result;
}
