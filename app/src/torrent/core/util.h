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

/* Throughput telemetry of the original client: compiled, never enabled. */
static inline int telemetry_enabled(void) { return 0; }
static inline uint32_t telemetry_generation(void) { return 1; }
static inline void telemetry_log(const char *stage, const char *tag,
                                 const char *fmt, ...) {
    (void)stage; (void)tag; (void)fmt;
}

/* Hex encode 20-byte hash into buf[41] */
void hex20(char buf[41], const uint8_t hash[20]);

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
