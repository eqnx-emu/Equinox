/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). Equinox keeps the clock, the bitfield helpers and log_msg; the
 * log file, its flush thread and the telemetry switch were removed (the log
 * goes to a sink the app sets, telemetry is always off).
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Monotonic time in milliseconds */
uint64_t now_ms(void);
/* Monotonic time in microseconds, for aggregate performance timing. */
uint64_t now_us(void);

/* Where log_msg lines go; NULL (the default) drops them. Called from the
   torrent, announce and hash threads, so the sink must be thread-safe. Set it
   before the first torrent is created. */
typedef void (*log_sink_fn)(const char *line);
void log_set_sink(log_sink_fn sink);
void log_msg(const char *fmt, ...);

/* Equinox: the counters of the performance log (app/src/perf_log.cpp). Off,
   a measured place costs the test of perf_on; on, a few atomic adds. `us` is
   a time, or for PERF_HASH_QUEUE the length of the queue a piece joins, for
   PERF_STREAM_HELD the bytes held after a put. */
enum {
    PERF_TORRENT_TICK,
    PERF_STORAGE_WRITE,
    PERF_STORAGE_FLUSH,
    PERF_HASH_QUEUE,
    PERF_HASH_WAIT,
    PERF_INSTALL_READ,
    PERF_INSTALL_DECODE,
    PERF_INSTALL_WRITE,
    PERF_LIBRARY_REMARK,
    PERF_LIBRARY_ARRANGE,
    PERF_LIBRARY_FILL,
    PERF_LIBRARY_COVERS,
    PERF_LIBRARY_DRAW,
    PERF_STREAM_HELD,     /* install while downloading: a piece's bytes held for the installer */
    PERF_STREAM_FULL,     /* the engine held back: as much held as allowed */
    PERF_STREAM_STARVED,  /* the installer waited for bytes */
    PERF_COUNTERS
};
typedef struct {
    uint64_t count, total_us, max_us, bytes;
} perf_counter_t;
/* Set once at start, before any other thread. */
extern int perf_on;
void perf_add(int counter, uint64_t us, uint64_t bytes);
/* What was added since the last take. */
perf_counter_t perf_take(int counter);

/* Throughput telemetry of the original client: compiled, never enabled. */
static inline int telemetry_enabled(void) { return 0; }
static inline uint32_t telemetry_generation(void) { return 1; }
static inline void telemetry_log(const char *stage, const char *tag,
                                 const char *fmt, ...) {
    (void)stage; (void)tag; (void)fmt;
}

/* Hex encode 20-byte hash into buf[41] */
void hex20(char buf[41], const uint8_t hash[20]);

/* The first 8 hex digits of an info hash, for the log. */
void hash8(char buf[9], const uint8_t hash[20]);

/* A tag of a peer for the log, in place of its address: the same address
   (network order) gets the same tag for the life of the process. */
void peer_tag(char buf[9], uint32_t ip, uint16_t port);

/* Random bytes — implemented differently per platform */
void rand_bytes(uint8_t *buf, size_t n);

/* Bitfield helpers (pieces/have bitfield: MSB first per BT spec) */
static inline int bf_has(const uint8_t *bf, uint32_t idx) {
    return (bf[idx/8] >> (7 - idx%8)) & 1;
}
static inline void bf_set(uint8_t *bf, uint32_t idx) {
    bf[idx/8] |= (1u << (7 - idx%8));
}
static inline void bf_clear(uint8_t *bf, uint32_t idx) {
    bf[idx >> 3] &= (uint8_t)~(0x80u >> (idx & 7));
}

#ifdef __cplusplus
}
#endif
