/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0, src/core/dht.c): the glue layer for jech's dht.c (MIT,
 * ../vendor/dht). Implements the user-provided callbacks and wraps the public
 * API. Equinox adds:
 *  - dht_engine_hold, for streams and runners (see dht.h);
 *  - a fresh search for every session once the routing table gets its first
 *    good node, so a cold start does not wait the 60 s re-search;
 *  - a fixed stack for the engine thread, a Winsock branch for the desktop
 *    test build, and a bootstrap override for the tests;
 *  - dht_add_node, for the nodes that peers announce with PORT (BEP 5).
 */
#include "dht.h"
#include "util.h"
/* dht.h needs stdio.h for FILE* declaration */
#include <stdio.h>
#include "../vendor/dht/dht.h"
#include "sha1.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

/* Equinox: below the UI thread (0x20, main.cpp). Threads inherit their
   creator's priority, and the engine is created by a torrent thread. */
#define DHT_THREAD_PRIORITY 0x2C

static time_t now_sec(void) {
    return (time_t)(now_ms() / 1000u);
}

static void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* ---- jech dht.c user-provided callbacks ---- */

/* dht_hash: SHA-1 */
void dht_hash(void *hash_return, int hash_size,
              const void *v1, int len1,
              const void *v2, int len2,
              const void *v3, int len3) {
    sha1_ctx_t ctx;
    sha1_init(&ctx);
    if (v1 && len1 > 0) sha1_update(&ctx, v1, len1);
    if (v2 && len2 > 0) sha1_update(&ctx, v2, len2);
    if (v3 && len3 > 0) sha1_update(&ctx, v3, len3);
    uint8_t digest[20];
    sha1_final(&ctx, digest);
    int n = hash_size < 20 ? hash_size : 20;
    memcpy(hash_return, digest, n);
}

int dht_random_bytes(void *buf, size_t size) {
    rand_bytes((uint8_t*)buf, size);
    return 0;
}

int dht_blacklisted(const struct sockaddr *sa, int salen) {
    (void)sa; (void)salen;
    return 0; /* no blacklist */
}

/* Equinox: errors after which the socket itself is gone (the console slept,
   the network service dropped it). Not ECONNREFUSED or WSAECONNRESET: on a
   UDP socket those are one node's ICMP answer. */
static int dht_fatal_error(int err) {
#ifdef _WIN32
    return err == WSAENOTSOCK || err == WSAENETDOWN || err == WSAENETRESET ||
           err == WSAECONNABORTED || err == WSAESHUTDOWN;
#else
    return err == EPIPE || err == EBADF || err == ENOTSOCK ||
           err == ENETDOWN || err == ENETRESET || err == ECONNABORTED;
#endif
}

/* One node's ICMP answer to an earlier datagram (port or host unreachable),
   which a UDP recv reports once. Not a sign of a dead socket. */
static int dht_icmp_error(int err) {
#ifdef _WIN32
    return err == WSAECONNRESET || err == WSAECONNREFUSED ||
           err == WSAEHOSTUNREACH || err == WSAENETUNREACH;
#else
    return err == ECONNREFUSED || err == ECONNRESET ||
           err == EHOSTUNREACH || err == ENETUNREACH;
#endif
}

/* The first fatal send error since the engine thread last looked; 0 none. */
static atomic_int g_send_fatal;

/* The kind of address, for the logs: never the address itself. */
static const char *dht_addr_class(const struct sockaddr *to, int tolen) {
    if (!to || tolen < (int)sizeof(struct sockaddr_in) ||
        to->sa_family != AF_INET)
        return "not-v4";
    const uint8_t *a =
        (const uint8_t*)&((const struct sockaddr_in*)to)->sin_addr;
    if (a[0] == 0) return "zero";
    if (a[0] == 127) return "loopback";
    if (a[0] == 10 || (a[0] == 172 && (a[1] & 0xF0) == 16) ||
        (a[0] == 192 && a[1] == 168)) return "private";
    if (a[0] == 100 && (a[1] & 0xC0) == 64) return "cgnat";
    if (a[0] == 169 && a[1] == 254) return "link-local";
    if (a[0] >= 224 && a[0] < 240) return "multicast";
    if (a[0] >= 240) return "reserved";
    return "public";
}

/* sendto wrapper — called by dht.c to send packets. Always under jech_mu
   (the engine thread, an attach or a PORT ping), which guards the statics. */
int dht_sendto(int s, const void *buf, int len, int flags,
               const struct sockaddr *to, int tolen) {
    static uint64_t last_log_ms = 0;
    static uint32_t suppressed = 0;
    const char *cls = dht_addr_class(to, tolen);
    int port0 = strcmp(cls, "not-v4") == 0 ? 0 :
                ((const struct sockaddr_in*)to)->sin_port == 0;
    int r;
    int err;
    if (port0 || strcmp(cls, "zero") == 0 || strcmp(cls, "multicast") == 0 ||
        strcmp(cls, "reserved") == 0) {
        /* Nobody to send to: no IPC to the network service for it. */
        r = -1;
        err = -1;
    } else {
        r = (int)sendto(s, (const char*)buf, len, flags, to, (socklen_t)tolen);
        if (r >= 0)
            return r;
        err = net_last_error();
        if (dht_fatal_error(err)) {
            int none = 0;
            atomic_compare_exchange_strong(&g_send_fatal, &none, err);
        }
    }
    uint64_t now = now_ms();
    if (now - last_log_ms >= 10000) {
        /* Equinox: the errno 22 bursts of the 20261207g test. The family,
           the length, the first byte (sa_len on a BSD stack), a zero port
           and the kind of address tell a bad address from a bad socket. */
        if (err < 0)
            log_msg("[dht] sendto skipped: no route class=%s port0=%d "
                    "suppressed=%u\n", cls, port0, suppressed);
        else
            log_msg("[dht] sendto failed errno=%d fam=%d len=%d b0=%u "
                    "class=%s suppressed=%u\n", err,
                    to ? (int)to->sa_family : -1, tolen,
                    to ? (unsigned)((const uint8_t*)to)[0] : 0u, cls,
                    suppressed);
        last_log_ms = now;
        suppressed = 0;
    } else {
        suppressed++;
    }
    return r;
}

/* ---- node cache (fast warm start) ---- */

static char g_cache_path[512];

void dht_engine_set_cache_path(const char *path) {
    if (!path) {
        g_cache_path[0] = '\0';
        return;
    }
    snprintf(g_cache_path, sizeof(g_cache_path), "%s", path);
}

int dht_cache_read(const char *path, uint8_t node_id[20],
                   uint8_t (*nodes)[6], int max_nodes) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t magic[4], cnt_le[2];
    int ok = fread(magic, 1, 4, f) == 4 &&
             memcmp(magic, DHT_CACHE_MAGIC, 4) == 0 &&
             fread(node_id, 1, 20, f) == 20 &&
             fread(cnt_le, 1, 2, f) == 2;
    int n = 0;
    if (ok) {
        n = cnt_le[0] | (cnt_le[1] << 8);
        if (n > DHT_CACHE_MAX_NODES) ok = 0;
    }
    if (ok) {
        if (n > max_nodes) n = max_nodes;
        ok = fread(nodes, 6, (size_t)n, f) == (size_t)n;
    }
    fclose(f);
    return ok ? n : -1;
}

int dht_cache_write(const char *path, const uint8_t node_id[20],
                    const uint8_t (*nodes)[6], int count) {
    if (count <= 0 || count > DHT_CACHE_MAX_NODES) return 0;
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    uint8_t cnt_le[2] = { (uint8_t)(count & 0xff), (uint8_t)(count >> 8) };
    int ok = fwrite(DHT_CACHE_MAGIC, 1, 4, f) == 4 &&
             fwrite(node_id, 1, 20, f) == 20 &&
             fwrite(cnt_le, 1, 2, f) == 2 &&
             fwrite(nodes, 6, (size_t)count, f) == (size_t)count;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        remove(tmp);
        return 0;
    }
    if (rename(tmp, path) != 0) {
        /* FAT (sdmc) may refuse rename-over-existing; retry after unlink. */
        remove(path);
        if (rename(tmp, path) != 0) {
            remove(tmp);
            return 0;
        }
    }
    return 1;
}

/* ---- shared engine ---- */

/* Per-session mailbox size: 256 compact endpoints. Full mailbox drops the
   newest peers; the periodic re-search refills them. */
#define DHT_SESSION_MAILBOX 256
/* Datagrams the engine thread handles per jech_mu hold. See the drain loop. */
#define DHT_DRAIN_PER_PASS  32

struct dht_session {
    uint8_t  info_hash[20];
    uint16_t announce_port;
    time_t   last_search;             /* under jech_mu */
    /* Mailbox ring; guarded by g_dht.jech_mu. */
    uint8_t  peers[DHT_SESSION_MAILBOX][6];
    int      head;
    int      count;
    struct dht_session *next;
};

/*
 * Lock order: lifecycle_mu -> jech_mu.
 *
 * lifecycle_mu (never taken by the engine thread) guards the refcount, the
 * hold count and the whole start / stop transitions, so an attach racing a
 * last detach blocks until teardown finishes and then does a fresh start —
 * warm from the cache that detach just persisted.
 *
 * jech_mu serialises every call into vendored jech code plus the session
 * list and mailboxes. dht_callback only ever runs inside jech calls, i.e.
 * with jech_mu already held: it must NOT re-lock it.
 */
static struct {
    pthread_mutex_t lifecycle_mu;
    pthread_mutex_t jech_mu;
    pthread_t  thread;
    atomic_int stop;
    socket_t   fd;
    uint8_t    node_id[20];
    int        refcount;              /* under lifecycle_mu */
    int        held;                  /* under lifecycle_mu */
    int        running;               /* engine thread alive, incl. idle */
    int        idle_gen;              /* cancels a pending idle-stop */
    struct dht_session *sessions;     /* under jech_mu */
    /* 1 while jech is initialised on fd. Written under jech_mu (start, stop,
       the engine thread's socket recovery); every jech call checks it. */
    int        jech_up;
    /* Engine-thread-only state. */
    int        bootstrapped;
    time_t     last_bootstrap;
    int        had_good;
    int        fd_closed;             /* the test hook closed fd already */
} g_dht = {
    .lifecycle_mu = PTHREAD_MUTEX_INITIALIZER,
    .jech_mu = PTHREAD_MUTEX_INITIALIZER,
    /* the rest zero-initialized */
};

/* Equinox: 0, the engine stops as soon as the last session goes (from a
   helper thread, so the detacher never waits for the join). The magnet →
   torrent handoff warm-starts from the node cache instead. */
static int g_idle_grace_ms = 0;
static atomic_uint g_idle_stoppers;

/* Equinox: bootstrap DNS runs on its own thread; the engine waits for it at
   most g_resolve_timeout_ms, checking the stop flag. */
/* Set under lifecycle_mu before the first attach (tests); read by the engine. */
static dht_resolve_fn g_resolve = net_resolve;
static int g_resolve_timeout_ms = 5000;
static atomic_int g_resolvers;                   /* live resolver threads */

/* Counters for the logs and the tests. */
static atomic_uint g_loops;
static atomic_uint g_recreated;
static atomic_uint g_resolve_timeouts;
static atomic_int  g_debug_break;
static atomic_int  g_reset_req;       /* dht_engine_network_reset() */
static atomic_int  g_debug_gap;       /* tests: the next turn sees a sleep */

/* No turn of the loop waits this long (poll 250 ms, DNS 5 s, naps 50 ms):
   a longer gap between two turns is the console sleeping. The DNS wait is
   configurable, so the limit grows with it. */
#define DHT_SLEEP_GAP_MS 10000

static uint64_t dht_sleep_gap_ms(void) {
    uint64_t dns = (uint64_t)g_resolve_timeout_ms + 2000u;
    return dns > DHT_SLEEP_GAP_MS ? dns : DHT_SLEEP_GAP_MS;
}

void dht_engine_set_idle_grace_ms(int ms) {
    if (ms < 0)
        ms = 0;
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    g_idle_grace_ms = ms;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
}

static void dht_callback(void *closure, int event,
                         const uint8_t *info_hash,
                         const void *data, size_t data_len) {
    (void)closure;
    /* Runs inside dht_periodic/dht_search with g_dht.jech_mu held by the
       caller — do not lock anything here. */
    if (event == DHT_EVENT_VALUES) {
        /* data is a list of compact IPv4 peers (6 bytes each). jech tags
           the event with the search's info-hash; deliver to every session
           attached to that hash. */
        const uint8_t *p = (const uint8_t*)data;
        int count = (int)(data_len / 6);
        for (struct dht_session *s = g_dht.sessions; s; s = s->next) {
            if (memcmp(s->info_hash, info_hash, 20) != 0)
                continue;
            for (int i = 0; i < count && s->count < DHT_SESSION_MAILBOX; i++) {
                int tail = (s->head + s->count) % DHT_SESSION_MAILBOX;
                memcpy(s->peers[tail], p + i * 6, 6);
                s->count++;
            }
        }
    } else if (event == DHT_EVENT_SEARCH_DONE) {
        log_msg("[dht] search done\n");
    }
}

/* Bootstrap nodes (well-known public DHT routers) */
static const struct { const char *host; uint16_t port; } BOOTSTRAP[] = {
    {"router.bittorrent.com",    6881},
    {"dht.transmissionbt.com",   6881},
    {"router.utorrent.com",      6881},
    {"dht.aelitis.com",          6881},
    {"dht.libtorrent.org",      25401},
    {"dht2.opentracker.is",      1337},
};
#define BOOTSTRAP_COUNT (sizeof(BOOTSTRAP)/sizeof(BOOTSTRAP[0]))

#ifdef EQX_DHT_OFF_BY_DEFAULT
static atomic_int g_enabled = 0;
#else
static atomic_int g_enabled = 1;
#endif

void dht_engine_set_enabled(int enabled) {
    atomic_store(&g_enabled, enabled ? 1 : 0);
}

/* Equinox: tests replace the public routers with local ones. */
#define BOOTSTRAP_OVERRIDE_MAX 8
static struct sockaddr_in g_bootstrap_override[BOOTSTRAP_OVERRIDE_MAX];
static int g_bootstrap_override_count;

void dht_engine_set_bootstrap(const struct sockaddr_in *nodes, int count) {
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    if (!nodes || count < 0) count = 0;
    if (count > BOOTSTRAP_OVERRIDE_MAX) count = BOOTSTRAP_OVERRIDE_MAX;
    if (count > 0)
        memcpy(g_bootstrap_override, nodes, (size_t)count * sizeof(*nodes));
    g_bootstrap_override_count = count;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
}

void dht_engine_set_resolver(dht_resolve_fn fn, int timeout_ms) {
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    g_resolve = fn ? fn : net_resolve;
    g_resolve_timeout_ms = timeout_ms > 0 ? timeout_ms : 5000;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
}

/* One bootstrap round of DNS, shared by the engine and the resolver thread.
   The last of the two to let go frees it, so an engine that stops waiting
   never waits for getaddrinfo. */
struct dht_resolve_job {
    atomic_int         refs;
    atomic_int         abandoned;
    dht_resolve_fn     fn;
    struct sockaddr_in addrs[BOOTSTRAP_COUNT];
    atomic_int         state[BOOTSTRAP_COUNT];  /* 0 pending, 1 ok, -1 failed */
    atomic_int         done;
};

static void dht_resolve_job_release(struct dht_resolve_job *job) {
    if (atomic_fetch_sub(&job->refs, 1) == 1)
        free(job);
}

static void *dht_resolver_main(void *arg) {
    struct dht_resolve_job *job = (struct dht_resolve_job*)arg;
    for (size_t i = 0; i < BOOTSTRAP_COUNT; i++) {
        if (atomic_load(&job->abandoned))
            break;
        struct sockaddr_in addr;
        int ok = job->fn(BOOTSTRAP[i].host, BOOTSTRAP[i].port, &addr);
        if (ok)
            job->addrs[i] = addr;          /* published by the store below */
        atomic_store(&job->state[i], ok ? 1 : -1);
    }
    atomic_store(&job->done, 1);
    dht_resolve_job_release(job);
    atomic_fetch_sub(&g_resolvers, 1);
    return NULL;
}

/* Engine thread, no lock held: DNS on a helper thread, waited for at most
   g_resolve_timeout_ms and never past a stop; the pings under jech_mu. */
static void dht_bootstrap_ping(void) {
    if (g_bootstrap_override_count > 0) {
        pthread_mutex_lock(&g_dht.jech_mu);
        if (g_dht.jech_up)
            for (int i = 0; i < g_bootstrap_override_count; i++)
                dht_ping_node((struct sockaddr*)&g_bootstrap_override[i],
                              sizeof(g_bootstrap_override[i]));
        pthread_mutex_unlock(&g_dht.jech_mu);
        return;
    }
    if (atomic_load(&g_resolvers) > 0) {
        /* The last round's getaddrinfo is still stuck: never stack another. */
        log_msg("[dht] bootstrap skipped: DNS still busy\n");
        return;
    }
    struct dht_resolve_job *job =
        (struct dht_resolve_job*)calloc(1, sizeof(*job));
    if (!job)
        return;
    atomic_store(&job->refs, 2);
    job->fn = g_resolve;
    atomic_fetch_add(&g_resolvers, 1);
    pthread_t th;
    if (pthread_create(&th, NULL, dht_resolver_main, job) != 0) {
        atomic_fetch_sub(&g_resolvers, 1);
        free(job);
        log_msg("[dht] bootstrap: no DNS thread\n");
        return;
    }
    pthread_detach(th);

    uint64_t start = now_ms();
    while (!atomic_load(&job->done) && !atomic_load(&g_dht.stop) &&
           now_ms() - start < (uint64_t)g_resolve_timeout_ms)
        sleep_ms(50);

    struct sockaddr_in addrs[BOOTSTRAP_COUNT];
    int resolved[BOOTSTRAP_COUNT];
    int count = 0;
    for (size_t i = 0; i < BOOTSTRAP_COUNT; i++) {
        resolved[i] = atomic_load(&job->state[i]) == 1;
        if (resolved[i]) {
            addrs[i] = job->addrs[i];
            count++;
            log_msg("[dht] bootstrap -> %s:%u\n",
                    BOOTSTRAP[i].host, BOOTSTRAP[i].port);
        }
    }
    if (!atomic_load(&job->done)) {
        atomic_store(&job->abandoned, 1);
        if (!atomic_load(&g_dht.stop)) {
            atomic_fetch_add(&g_resolve_timeouts, 1);
            log_msg("[dht] bootstrap DNS gave up after %u ms (%d of %u)\n",
                    (unsigned)(now_ms() - start), count,
                    (unsigned)BOOTSTRAP_COUNT);
        }
    }
    dht_resolve_job_release(job);
    if (atomic_load(&g_dht.stop) || count == 0)
        return;

    pthread_mutex_lock(&g_dht.jech_mu);
    if (g_dht.jech_up)
        for (size_t i = 0; i < BOOTSTRAP_COUNT; i++)
            if (resolved[i])
                dht_ping_node((struct sockaddr*)&addrs[i], sizeof(addrs[i]));
    pthread_mutex_unlock(&g_dht.jech_mu);
}

/* Closes the engine's socket unless the test hook closed it already. */
static void dht_close_fd(void) {
    if (!g_dht.fd_closed)
        net_close(g_dht.fd);
    g_dht.fd = INVALID_SOCK;
    g_dht.fd_closed = 0;
}

/* Engine thread. A new socket and a fresh jech on the same node ID, keeping
   the good nodes: after a console sleep the old socket only answers EPIPE.
   Returns 1 when jech is up again. */
static int dht_engine_recreate(void) {
    struct sockaddr_in sins[128];
    int num = 0, num6 = 0;
    pthread_mutex_lock(&g_dht.jech_mu);
    if (g_dht.jech_up) {
        num = 128;
        dht_get_nodes(sins, &num, NULL, &num6);
        dht_uninit();
        g_dht.jech_up = 0;
    }
    dht_close_fd();
    socket_t fd = net_udp_socket(DHT_SHARED_PORT);
    if (fd == INVALID_SOCK)
        fd = net_udp_socket(0); /* the port is still taken: any port will do */
    if (fd != INVALID_SOCK &&
        dht_init(fd, -1, g_dht.node_id, (const uint8_t*)"EQNX0001") < 0) {
        net_close(fd);
        fd = INVALID_SOCK;
    }
    if (fd != INVALID_SOCK) {
        g_dht.fd = fd;
        g_dht.jech_up = 1;
        for (int i = 0; i < num; i++)
            dht_ping_node((struct sockaddr*)&sins[i], sizeof(sins[i]));
        for (struct dht_session *s = g_dht.sessions; s; s = s->next)
            s->last_search = 0;
    }
    int up = g_dht.jech_up;
    pthread_mutex_unlock(&g_dht.jech_mu);
    if (!up)
        return 0;
    atomic_fetch_add(&g_recreated, 1);
    g_dht.had_good = 0;
    /* Known nodes get 30 s to answer before a DNS bootstrap. */
    g_dht.bootstrapped = num > 0;
    g_dht.last_bootstrap = now_sec();
    log_msg("[dht] socket recreated port=%u nodes=%d\n",
            net_local_port(fd), num);
    return 1;
}

static void *dht_thread_main(void *arg) {
    (void)arg;
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, DHT_THREAD_PRIORITY);
#endif
    time_t tosleep = 0;
    int dead = 0;            /* the socket is gone: wait, then recreate */
    int dead_streak = 0;     /* recreations without a datagram since */
    uint64_t retry_at = 0;
    int idle_wakes = 0;      /* poll returned at once with nothing to read */
    int reset = 0;           /* a network reset: bootstrap right after */
    const char *reset_from = "resume"; /* or "sleep gap": for the log */
    uint64_t last_turn = now_ms();
    time_t last_wall = time(NULL);
    while (!atomic_load(&g_dht.stop)) {
        atomic_fetch_add(&g_loops, 1);

        /* Equinox: the engine sees a console sleep on its own, as the
           torrent's sockets do (torrent.c), with no caller needed. Two
           clocks: the monotonic tick may stop while the console sleeps,
           the wall clock keeps going (a jump back is ignored). */
        uint64_t limit = dht_sleep_gap_ms();
        uint64_t turn = now_ms();
        uint64_t gap = turn - last_turn;
        last_turn = turn;
        time_t wall = time(NULL);
        if (wall != (time_t)-1 && last_wall != (time_t)-1 && wall > last_wall) {
            uint64_t wall_gap = (uint64_t)(wall - last_wall) * 1000u;
            /* Whole seconds: one more second so a 9.9 s turn is no sleep. */
            if (wall_gap > limit + 1000u && wall_gap > gap)
                gap = wall_gap;
        }
        last_wall = wall;
        if (atomic_exchange(&g_debug_gap, 0))
            gap = limit + 1;
        if (gap > limit) {
            log_msg("[dht] %u ms between two turns: the console slept\n",
                    (unsigned)gap);
            atomic_store(&g_reset_req, 1);
        }

        if (atomic_exchange(&g_reset_req, 0)) {
            /* The console woke up: a new socket now, no backoff. */
            log_msg("[dht] network reset\n");
            reset_from = gap > limit ? "sleep gap" : "resume";
            dead = 1;
            dead_streak = 0;
            retry_at = 0;
            reset = 1;
        }

        if (atomic_exchange(&g_debug_break, 0) && !g_dht.fd_closed) {
            /* Tests: the socket dies under the engine, as after a sleep. */
            net_close(g_dht.fd);
            g_dht.fd_closed = 1;
        }

        if (dead) {
            /* Never spins: 50 ms naps until the backoff ends. */
            if (now_ms() < retry_at) {
                sleep_ms(50);
                continue;
            }
            if (dht_engine_recreate()) {
                dead = 0;
                idle_wakes = 0;
                tosleep = 0;
                if (reset) {
                    log_msg("[dht] resume reopen result=ok from=%s port=%u\n",
                            reset_from, net_local_port(g_dht.fd));
                    /* Known nodes pinged and DNS bootstrap at once. */
                    g_dht.bootstrapped = 0;
                    reset = 0;
                }
            } else {
                dead_streak++;
                long wait = 500L << (dead_streak < 6 ? dead_streak : 6);
                if (wait > 30000) wait = 30000;
                retry_at = now_ms() + (uint64_t)wait;
                if (reset)
                    log_msg("[dht] resume reopen result=failed from=%s "
                            "retry_ms=%ld\n", reset_from, wait);
                else
                    log_msg("[dht] socket recreate failed, retry in %ld ms\n",
                            wait);
                continue;
            }
        }

        int has_sessions;
        pthread_mutex_lock(&g_dht.jech_mu);
        has_sessions = g_dht.sessions != NULL;
        pthread_mutex_unlock(&g_dht.jech_mu);
        if (!g_dht.bootstrapped && has_sessions) {
            dht_bootstrap_ping();
            g_dht.bootstrapped = 1;
            g_dht.last_bootstrap = now_sec();
            if (atomic_load(&g_dht.stop))
                break;
        }

        /* Cap the poll timeout so the stop flag and the 30s/60s cadences
           below stay responsive regardless of jech's tosleep. */
        int timeout_ms = 250;
        if (tosleep > 0 && tosleep * 1000 < timeout_ms)
            timeout_ms = (int)(tosleep * 1000);
        struct pollfd pfd;
        pfd.fd = g_dht.fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int r = poll(&pfd, 1, timeout_ms);
        int fatal = 0;
        if (r < 0) {
            int err = net_last_error();
#ifdef _WIN32
            if (err != WSAEINTR)
#else
            if (err != EINTR)
#endif
                fatal = err ? err : -1;
        } else if (r > 0 && (pfd.revents & (POLLNVAL | POLLHUP))) {
            fatal = -2;
        } else if (r > 0 && (pfd.revents & POLLERR) &&
                   !(pfd.revents & POLLIN)) {
            /* SO_ERROR clears a queued ICMP error; a dead socket keeps
               failing, or fails the getsockopt itself. */
            int err = net_socket_error(g_dht.fd);
            if (dht_fatal_error(err))
                fatal = err;
        }

        int got = 0;
        int recv_err = 0;    /* an ICMP answer, not a dead socket */
        pthread_mutex_lock(&g_dht.jech_mu);
        if (!fatal && r > 0 && (pfd.revents & POLLIN)) {
            /* Read all pending UDP datagrams. Leave one byte at the end so
               we can null-terminate: jech requires buf[buflen]=='\0'. */
            uint8_t buf[4096];
            struct sockaddr_in from;
            socklen_t fromlen;
            /* Bounded per pass: jech_mu is also taken by the torrent threads
               (dht_session_poll), so an unbounded drain lets a DHT burst park
               a peer event loop for as long as the socket keeps yielding
               datagrams. Leftovers stay queued for the next poll(), which
               returns immediately while the socket is still readable. */
            for (int drained = 0; drained < DHT_DRAIN_PER_PASS; drained++) {
                fromlen = sizeof(from);
                int n = (int)recvfrom(g_dht.fd, (char*)buf, sizeof(buf) - 1, 0,
                                      (struct sockaddr*)&from, &fromlen);
                if (n < 0) {
                    int err = net_last_error();
                    if (dht_fatal_error(err))
                        fatal = err;
                    else if (dht_icmp_error(err))
                        recv_err = 1; /* any other error still counts */
                    break;
                }
                got++;
                buf[n] = '\0';
                dht_periodic(buf, (size_t)n, (struct sockaddr*)&from,
                             (int)fromlen, &tosleep, dht_callback, NULL);
            }
        }
        if (!fatal) {
            /* Drive timers even when no datagram arrived. */
            dht_periodic(NULL, 0, NULL, 0, &tosleep, dht_callback, NULL);
        }

        int g = 0, d = 0, c = 0, in = 0;
        dht_nodes(AF_INET, &g, &d, &c, &in);
        time_t now = now_sec();
        /* Equinox: no sessions, nothing to bootstrap for. */
        int rebootstrap = !fatal && has_sessions && g == 0 &&
                          now - g_dht.last_bootstrap > 30;
        /* Equinox: the searches issued before the first node answered had
           nobody to ask; search again now instead of in 60 s. */
        int first_good = g > 0 && !g_dht.had_good;
        if (first_good) {
            g_dht.had_good = 1;
            log_msg("[dht] first good node: searching again\n");
        }

        /* Re-issue every session's search periodically. A pure-lookup
           session (announce port 0) rides a port-carrying session's search
           for the same hash instead of clobbering its announce port. */
        for (struct dht_session *s = fatal ? NULL : g_dht.sessions; s;
             s = s->next) {
            if (!first_good && now - s->last_search <= 60)
                continue;
            if (s->announce_port == 0) {
                int covered = 0;
                for (struct dht_session *o = g_dht.sessions; o; o = o->next)
                    if (o != s && o->announce_port != 0 &&
                        memcmp(o->info_hash, s->info_hash, 20) == 0) {
                        covered = 1;
                        break;
                    }
                if (covered) {
                    s->last_search = now;
                    continue;
                }
            }
            dht_search(s->info_hash, s->announce_port, AF_INET,
                       dht_callback, NULL);
            s->last_search = now;
        }
        pthread_mutex_unlock(&g_dht.jech_mu);

        if (!fatal)
            fatal = atomic_exchange(&g_send_fatal, 0);
        if (fatal) {
            long wait = 500L << (dead_streak < 6 ? dead_streak : 6);
            if (wait > 30000) wait = 30000;
            log_msg("[dht] socket dead err=%d: recreate in %ld ms\n",
                    fatal, wait);
            dead = 1;
            dead_streak++;
            retry_at = now_ms() + (uint64_t)wait;
            continue;
        }
        if (got > 0 || r == 0) {
            if (got > 0)
                dead_streak = 0;
            idle_wakes = 0;
        } else {
            /* poll woke without a datagram: an ICMP error, a signal, or a
               socket that is not quite dead. Never loop on it at full speed;
               a long run of them is a dead socket. */
            if (!recv_err && ++idle_wakes >= 40) {
                log_msg("[dht] socket keeps waking with nothing to read\n");
                atomic_store(&g_send_fatal, -3);
                idle_wakes = 0;
            }
            sleep_ms(10);
        }

        if (rebootstrap) {
            log_msg("[dht] no good nodes, re-bootstrapping\n");
            dht_bootstrap_ping();
            g_dht.last_bootstrap = now;
        }
    }
    return NULL;
}

/* Both engine_start and engine_stop run under lifecycle_mu with no engine
   thread alive, so they may call jech directly. */
static int dht_engine_start(void) {
    uint8_t node_id[20];
    rand_bytes(node_id, 20);

    /* Warm start: a cached node list from the last orderly teardown. The
       stored node ID is reused so remote buckets that still remember us keep
       us as the same node. */
    uint8_t cached_nodes[DHT_CACHE_MAX_NODES][6];
    int cached_count = -1;
    if (g_cache_path[0]) {
        uint8_t cached_id[20];
        cached_count = dht_cache_read(g_cache_path, cached_id, cached_nodes,
                                      DHT_CACHE_MAX_NODES);
        if (cached_count >= 0)
            memcpy(node_id, cached_id, 20);
    }

    net_init();
    g_dht.fd = net_udp_socket(DHT_SHARED_PORT);
    if (g_dht.fd == INVALID_SOCK) {
        log_msg("[dht] UDP bind on %u failed\n", DHT_SHARED_PORT);
        return 0;
    }
    if (dht_init(g_dht.fd, -1, node_id, (const uint8_t*)"EQNX0001") < 0) {
        net_close(g_dht.fd);
        g_dht.fd = INVALID_SOCK;
        return 0;
    }
    memcpy(g_dht.node_id, node_id, 20);
    pthread_mutex_lock(&g_dht.jech_mu);
    g_dht.jech_up = 1;
    pthread_mutex_unlock(&g_dht.jech_mu);
    g_dht.fd_closed = 0;
    atomic_store(&g_send_fatal, 0);
    atomic_store(&g_reset_req, 0); /* a fresh socket already */

    /* Ping cached nodes instead of inserting them: live ones reply and enter
       the routing table with their true ID (jech marks ping replies as
       confirmed), dead ones never pollute it. */
    for (int i = 0; i < cached_count; i++) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        memcpy(&addr.sin_addr, cached_nodes[i], 4);
        memcpy(&addr.sin_port, cached_nodes[i] + 4, 2);
        dht_ping_node((struct sockaddr*)&addr, sizeof(addr));
    }
    if (cached_count > 0)
        log_msg("[dht] cache: pinged %d nodes\n", cached_count);

    /* Sessions kept through a hold search again as soon as the thread runs. */
    pthread_mutex_lock(&g_dht.jech_mu);
    for (struct dht_session *s = g_dht.sessions; s; s = s->next)
        s->last_search = 0;
    pthread_mutex_unlock(&g_dht.jech_mu);

    atomic_store(&g_dht.stop, 0);
    g_dht.bootstrapped = 0;
    g_dht.last_bootstrap = 0;
    g_dht.had_good = 0;
    pthread_attr_t attr;
    int attr_ok = pthread_attr_init(&attr) == 0;
    if (attr_ok)
        pthread_attr_setstacksize(&attr, DHT_THREAD_STACK);
    int created = pthread_create(&g_dht.thread, attr_ok ? &attr : NULL,
                                 dht_thread_main, NULL) == 0;
    if (attr_ok)
        pthread_attr_destroy(&attr);
    if (!created) {
        pthread_mutex_lock(&g_dht.jech_mu);
        dht_uninit();
        g_dht.jech_up = 0;
        pthread_mutex_unlock(&g_dht.jech_mu);
        dht_close_fd();
        return 0;
    }
    g_dht.running = 1;
    log_msg("[dht] init port=%u\n", DHT_SHARED_PORT);
    return 1;
}

/* Caller holds lifecycle_mu. jech_mu is taken here because this also runs
   while the engine thread is still alive (last detach, idle grace). */
static void dht_engine_persist_cache(void) {
    if (!g_cache_path[0] || !g_dht.running)
        return;
    struct sockaddr_in sins[128];
    int num = 128, num6 = 0;
    /* num6 must be a real pointer: dht_get_nodes writes *num6
       unconditionally. */
    pthread_mutex_lock(&g_dht.jech_mu);
    if (g_dht.jech_up)
        dht_get_nodes(sins, &num, NULL, &num6);
    else
        num = 0;
    pthread_mutex_unlock(&g_dht.jech_mu);
    if (num <= 0)
        return;
    uint8_t nodes[128][6];
    for (int i = 0; i < num; i++) {
        memcpy(nodes[i], &sins[i].sin_addr, 4);
        memcpy(nodes[i] + 4, &sins[i].sin_port, 2);
    }
    if (dht_cache_write(g_cache_path, g_dht.node_id,
                        (const uint8_t (*)[6])nodes, num))
        log_msg("[dht] saved %d nodes\n", num);
}

static void dht_engine_stop(void) {
    atomic_store(&g_dht.stop, 1);
    pthread_join(g_dht.thread, NULL);

    /* Persist good nodes for the next warm start. Skipped when the table is
       empty so an offline session cannot clobber a useful cache. */
    dht_engine_persist_cache();
    pthread_mutex_lock(&g_dht.jech_mu);
    if (g_dht.jech_up)
        dht_uninit();
    g_dht.jech_up = 0;
    pthread_mutex_unlock(&g_dht.jech_mu);
    dht_close_fd();
    g_dht.running = 0;
    log_msg("[dht] stopped\n");
}

/* Stop all process-owned DHT workers before the Switch NRO exits. */
int dht_engine_shutdown(void) {
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    if (g_dht.refcount != 0) {
        int active = g_dht.refcount;
        pthread_mutex_unlock(&g_dht.lifecycle_mu);
        log_msg("[dht] shutdown deferred: %d live sessions\n", active);
        return 0;
    }
    g_dht.idle_gen++;
    g_idle_grace_ms = 0;
    if (g_dht.running)
        dht_engine_stop();
    pthread_mutex_unlock(&g_dht.lifecycle_mu);

    /* Idle-stop helpers are short-lived but detached. Wait for any cancelled
       helpers to observe the generation change and finish before process exit. */
    while (atomic_load(&g_idle_stoppers) != 0)
        sleep_ms(1);
    /* No thread may outlive the NRO (main.cpp): the exit waits for a
       resolver stuck in getaddrinfo, as the engine's join used to. Only
       here; the engine and the detach never wait for one. */
    uint64_t start = now_ms();
    int logged = 0;
    while (atomic_load(&g_resolvers) != 0) {
        if (!logged && now_ms() - start >= 2000) {
            log_msg("[dht] shutdown: waiting for %d DNS threads\n",
                    atomic_load(&g_resolvers));
            logged = 1;
        }
        sleep_ms(10);
    }
    if (logged)
        log_msg("[dht] shutdown: DNS threads done after %u ms\n",
                (unsigned)(now_ms() - start));
    return 1;
}

void dht_engine_hold(int hold) {
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    if (hold) {
        if (g_dht.held++ == 0 && g_dht.running) {
            g_dht.idle_gen++; /* a pending idle stop has nothing left to do */
            dht_engine_stop();
            log_msg("[dht] held: stopped with %d sessions\n", g_dht.refcount);
        }
    } else if (g_dht.held > 0 && --g_dht.held == 0) {
        if (g_dht.refcount > 0 && !g_dht.running) {
            if (dht_engine_start())
                log_msg("[dht] released: started for %d sessions\n", g_dht.refcount);
            else
                log_msg("[dht] released: the engine did not start\n");
        }
    }
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
}

static void *dht_idle_stop_main(void *arg) {
    int gen = (int)(intptr_t)arg;
    int grace;
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    grace = g_idle_grace_ms;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
    /* grace 0: straight to the stop below, which a shutdown or an attach
       since the detach cancels through idle_gen. */
    uint64_t start = now_ms();
    while (grace > 0 && now_ms() - start < (uint64_t)grace) {
        sleep_ms(100);
        pthread_mutex_lock(&g_dht.lifecycle_mu);
        int cancel = (g_dht.refcount > 0 || g_dht.idle_gen != gen ||
                      !g_dht.running);
        pthread_mutex_unlock(&g_dht.lifecycle_mu);
        if (cancel) {
            atomic_fetch_sub(&g_idle_stoppers, 1);
            return NULL;
        }
    }
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    if (g_dht.refcount == 0 && g_dht.idle_gen == gen && g_dht.running) {
        log_msg("[dht] idle stop after %u ms\n", (unsigned)(now_ms() - start));
        dht_engine_stop();
    }
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
    atomic_fetch_sub(&g_idle_stoppers, 1);
    return NULL;
}

dht_session_t *dht_attach(const uint8_t info_hash[20],
                          uint16_t announce_port) {
    if (!atomic_load(&g_enabled))
        return NULL;
    struct dht_session *s =
        (struct dht_session*)calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    memcpy(s->info_hash, info_hash, 20);
    s->announce_port = announce_port;

    pthread_mutex_lock(&g_dht.lifecycle_mu);
    int warm = g_dht.running;
    if (g_dht.refcount == 0 && g_dht.running) {
        /* Cancel the idle-stop; reuse the live routing table. */
        g_dht.idle_gen++;
    } else if (!g_dht.running && !g_dht.held && !dht_engine_start()) {
        pthread_mutex_unlock(&g_dht.lifecycle_mu);
        free(s);
        return NULL;
    }
    g_dht.refcount++;
    pthread_mutex_lock(&g_dht.jech_mu);
    s->next = g_dht.sessions;
    g_dht.sessions = s;
    /* Kick off the search immediately; found peers may land in the mailbox
       before this even returns (jech serves local storage inline).
       last_search stays 0 so the engine thread re-issues once shortly after
       the bootstrap pings have had a chance to reply, then every 60 s.
       Held, the search waits for the release (dht_engine_start). */
    if (g_dht.running && g_dht.jech_up)
        dht_search(s->info_hash, s->announce_port, AF_INET, dht_callback, NULL);
    pthread_mutex_unlock(&g_dht.jech_mu);
    int sessions = g_dht.refcount;
    int held = g_dht.held;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);

    log_msg("[dht] attach announce_port=%u sessions=%d%s%s\n",
            announce_port, sessions, warm ? " warm" : "", held ? " held" : "");
    return s;
}

void dht_detach(dht_session_t *s) {
    if (!s)
        return;
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    pthread_mutex_lock(&g_dht.jech_mu);
    for (struct dht_session **it = &g_dht.sessions; *it; it = &(*it)->next) {
        if (*it == s) {
            *it = s->next;
            break;
        }
    }
    pthread_mutex_unlock(&g_dht.jech_mu);
    g_dht.refcount--;
    if (g_dht.refcount == 0 && g_dht.running) {
        /* Equinox: the stop (join, cache write, close) runs on a helper, even
           with no grace, so the detacher never waits on the engine. */
        if (g_idle_grace_ms > 0)
            dht_engine_persist_cache(); /* a kill during the grace still warm-starts */
        int gen = ++g_dht.idle_gen;
        pthread_t idle;
        atomic_fetch_add(&g_idle_stoppers, 1);
        if (pthread_create(&idle, NULL, dht_idle_stop_main,
                           (void*)(intptr_t)gen) == 0) {
            pthread_detach(idle);
        } else {
            atomic_fetch_sub(&g_idle_stoppers, 1);
            dht_engine_stop();
        }
    }
    int sessions = g_dht.refcount;
    int idle = (sessions == 0 && g_dht.running);
    pthread_mutex_unlock(&g_dht.lifecycle_mu);

    free(s);
    log_msg("[dht] detach sessions=%d%s\n",
            sessions, idle ? " idle" : "");
}

int dht_session_poll(dht_session_t *s, uint8_t (*out)[6], int max) {
    if (!s || max <= 0)
        return 0;
    pthread_mutex_lock(&g_dht.jech_mu);
    int n = 0;
    while (n < max && s->count > 0) {
        memcpy(out[n], s->peers[s->head], 6);
        s->head = (s->head + 1) % DHT_SESSION_MAILBOX;
        s->count--;
        n++;
    }
    pthread_mutex_unlock(&g_dht.jech_mu);
    return n;
}

void dht_add_node(uint32_t ip, uint16_t port) {
    if (!ip || !port)
        return;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ip;
    addr.sin_port = port;
    /* Called from a torrent's tick, while a start or a stop can hold
     * lifecycle_mu across a bootstrap or a join: a busy lock drops this ping
     * (the peer's next connection sends PORT again), never the tick. */
    if (pthread_mutex_trylock(&g_dht.lifecycle_mu) != 0)
        return;
    if (g_dht.running) {
        pthread_mutex_lock(&g_dht.jech_mu);
        if (g_dht.jech_up)
            dht_ping_node((struct sockaddr*)&addr, sizeof(addr));
        pthread_mutex_unlock(&g_dht.jech_mu);
    }
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
}

int dht_shared_running(void) {
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    int n = g_dht.running;
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
    return n;
}

void dht_shared_nodes(int *good, int *dubious) {
    int g = 0, d = 0, c = 0, in = 0;
    pthread_mutex_lock(&g_dht.lifecycle_mu);
    if (g_dht.running) {
        pthread_mutex_lock(&g_dht.jech_mu);
        if (g_dht.jech_up)
            dht_nodes(AF_INET, &g, &d, &c, &in);
        pthread_mutex_unlock(&g_dht.jech_mu);
    }
    pthread_mutex_unlock(&g_dht.lifecycle_mu);
    *good = g;
    *dubious = d;
}

void dht_engine_network_reset(void) {
    /* Never blocks: the engine thread does the work on its next turn
       (<= 250 ms). Stopped or held, the next start makes a new socket. */
    atomic_store(&g_reset_req, 1);
}

void dht_engine_debug_sleep_gap(void) {
    atomic_store(&g_debug_gap, 1);
}

void dht_engine_debug_break_socket(void) {
    atomic_store(&g_debug_break, 1);
}

void dht_engine_debug_stats(dht_engine_debug_stats_t *out) {
    out->loops = atomic_load(&g_loops);
    out->recreated = atomic_load(&g_recreated);
    out->resolve_timeouts = atomic_load(&g_resolve_timeouts);
    out->resolvers = atomic_load(&g_resolvers);
    out->reset_pending = atomic_load(&g_reset_req);
}
