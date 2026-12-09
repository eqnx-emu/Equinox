/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0, src/core/dht.h). Equinox adds dht_engine_hold (nothing of the DHT
 * runs during a stream or with a runner open), caps the tables of jech's
 * dht.c at build time (DHT_MAX_HASHES, DHT_MAX_PEERS, DHT_MAX_SEARCHES; see
 * CMakeLists.txt) and gives the engine thread a fixed stack.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "net.h" /* it has no C++ guard of its own */

/*
 * Shared DHT engine. jech's dht.c keeps its state in globals, so the process
 * owns exactly one engine; concurrent torrents (and the magnet fetch)
 * attach to it instead of racing to create their own. The first attach binds
 * the UDP socket on DHT_SHARED_PORT, warm-starts from the node cache and
 * spawns a dedicated engine thread; later attaches only refcount. After the
 * last detach a helper thread joins the engine, persists the node cache and
 * closes the socket. A socket that dies under the engine (a console sleep)
 * is recreated with a backoff, on the same node ID and known nodes.
 *
 * Each attachment is one info-hash search. Found peers land in a
 * per-session mailbox the owner drains from its own thread with
 * dht_session_poll — the engine thread never calls into attacher code.
 */
typedef struct dht_session dht_session_t;

#define DHT_SHARED_PORT 51412
/* The engine thread's stack: jech's parser keeps ~6 KiB of buffers on it, the
   datagram buffer 4 KiB, and log_msg its line and the app's sink. */
#define DHT_THREAD_STACK (64 * 1024)

/*
 * announce_port: this attachment's TCP listen port, announced to the swarm
 * (jech carries it per search); 0 = pure lookup without announce (magnet
 * fetch). Returns NULL only when the engine cannot start (UDP bind or
 * init failure). Attachments with the same info-hash share one search;
 * the most recent search issue wins the announce port. While the engine is
 * held, the attachment is kept and its search starts on release.
 */
dht_session_t *dht_attach(const uint8_t info_hash[20], uint16_t announce_port);
void           dht_detach(dht_session_t *s);

/*
 * Drain peers found for this session's info-hash; call from the owning
 * thread. out: compact IPv4 endpoints (4-byte address + 2-byte port,
 * network order). Returns the number of endpoints written.
 */
int dht_session_poll(dht_session_t *s, uint8_t (*out)[6], int max);

/*
 * Equinox. hold 1: the engine stops now (thread joined, node cache saved,
 * UDP socket closed), whether or not sessions are attached and without the
 * idle grace; until released, attach does not start it. hold 0: when
 * sessions are attached it starts again and searches for each of them.
 * Holds nest: each hold 1 needs its hold 0. Any thread but the engine's.
 */
void dht_engine_hold(int hold);

/*
 * Equinox. The network came back (resume from a console sleep): the engine
 * closes its UDP socket and opens a new one now, with no backoff, keeps the
 * node ID and the routing table's good nodes (pinged from the new socket)
 * and bootstraps again at once. Returns at once, from any thread, even the
 * UI's; the engine does it on its next turn. Nothing to do when stopped or
 * held: the next start opens a new socket anyway. The engine also does it
 * on its own when more than 10 s (or the DNS limit plus 2 s, if longer)
 * pass between two turns of its loop, on the monotonic or the wall clock.
 */
void dht_engine_network_reset(void);

/*
 * Equinox. A peer's PORT message (BEP 5): ping its DHT node, which enters the
 * routing table if it answers. ip and port in network order. Does nothing
 * while the engine is stopped or held, or starting or stopping (the ping is
 * dropped, the caller never waits). Any thread but the engine's.
 */
void dht_add_node(uint32_t ip, uint16_t port);

/*
 * Node-cache persistence (fast warm start). Set the path once at startup,
 * before any session exists; NULL or "" disables persistence (the default).
 * The first attach of a busy period pings the cached nodes (live ones
 * re-enter the routing table with their true ID within ~1s) and reuses the
 * stored node ID; the last detach rewrites the cache with the current good
 * nodes (atomic tmp+rename, skipped when the table is empty).
 */
void dht_engine_set_cache_path(const char *path);

/*
 * After the last session detaches, keep the UDP socket and routing table
 * alive for this many milliseconds. Default 0: the engine stops at once (on
 * a helper thread: dht_detach never joins the engine), and the next attach
 * warm-starts from the node cache.
 */
void dht_engine_set_idle_grace_ms(int ms);
/* Stop the engine and wait for its idle helper and DNS threads during
 * process exit (a stuck getaddrinfo too: no thread outlives the NRO).
 * Returns 0 without changing state if any attachment is still live. */
int dht_engine_shutdown(void);

/*
 * Equinox. 0: attach returns NULL (the torrents and the magnet fetch use the
 * trackers only). On by default; the desktop test build turns it off
 * (EQX_DHT_OFF_BY_DEFAULT) so the tests that do not test the DHT stay off the
 * network. Set before the first attach.
 */
void dht_engine_set_enabled(int enabled);

/*
 * Equinox, for tests: bootstrap routers to ping instead of the public ones
 * (NULL and 0: the public ones again). Set before the first attach.
 */
void dht_engine_set_bootstrap(const struct sockaddr_in *nodes, int count);

/*
 * Equinox, for tests: the bootstrap DNS (NULL: net_resolve) and how long the
 * engine waits for one round of it (<= 0: 5000 ms). The DNS runs on its own
 * thread; the engine thread gives up at the limit or at a stop, never
 * holding a lock. Set before the first attach.
 */
typedef int (*dht_resolve_fn)(const char *host, uint16_t port,
                              struct sockaddr_in *out);
void dht_engine_set_resolver(dht_resolve_fn fn, int timeout_ms);

/* Equinox, for tests and logs. */
typedef struct {
    unsigned loops;            /* engine loop turns, since the process began */
    unsigned recreated;        /* sockets recreated after one died */
    unsigned resolve_timeouts; /* bootstrap DNS rounds given up */
    int      resolvers;        /* DNS threads still running */
    int      reset_pending;    /* a network reset the engine has not taken */
} dht_engine_debug_stats_t;
void dht_engine_debug_stats(dht_engine_debug_stats_t *out);
/* The engine thread closes its socket under itself, as a console sleep does. */
void dht_engine_debug_break_socket(void);
/* The engine's next turn sees a gap longer than the sleep limit. */
void dht_engine_debug_sleep_gap(void);

/*
 * Cache file codec, exposed for tests. Format: "PXD1" magic, 20-byte node
 * ID, u16 LE count (<= DHT_CACHE_MAX_NODES), then count compact endpoints
 * (4-byte IPv4 + 2-byte port, network order). Read returns the node count
 * (clamped to max_nodes) or -1 when the file is missing or malformed;
 * write returns 1 on success.
 */
#define DHT_CACHE_MAGIC "PXD1"
#define DHT_CACHE_MAX_NODES 256
int dht_cache_read(const char *path, uint8_t node_id[20],
                   uint8_t (*nodes)[6], int max_nodes);
int dht_cache_write(const char *path, const uint8_t node_id[20],
                    const uint8_t (*nodes)[6], int count);

/* Stats for the shared engine's routing table. */
void dht_shared_nodes(int *good, int *dubious);

/* 1 while the engine thread is up (including idle grace after last detach). */
int dht_shared_running(void);

#ifdef __cplusplus
}
#endif
