/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). See util.h for what Equinox changed.
 */
#include "util.h"
#include "sha1.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000u);
}

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u +
           (uint64_t)(ts.tv_nsec / 1000u);
}

int perf_on = 0;
static _Atomic uint64_t g_perf[PERF_COUNTERS][4];

void perf_add(int counter, uint64_t us, uint64_t bytes) {
    if (counter < 0 || counter >= PERF_COUNTERS)
        return;
    _Atomic uint64_t *c = g_perf[counter];
    atomic_fetch_add_explicit(&c[0], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&c[1], us, memory_order_relaxed);
    uint64_t most = atomic_load_explicit(&c[2], memory_order_relaxed);
    while (us > most && !atomic_compare_exchange_weak_explicit(&c[2], &most, us, memory_order_relaxed,
                                                               memory_order_relaxed)) {
    }
    atomic_fetch_add_explicit(&c[3], bytes, memory_order_relaxed);
}

perf_counter_t perf_take(int counter) {
    perf_counter_t out = {0, 0, 0, 0};
    if (counter < 0 || counter >= PERF_COUNTERS)
        return out;
    _Atomic uint64_t *c = g_perf[counter];
    out.count = atomic_exchange_explicit(&c[0], 0, memory_order_relaxed);
    out.total_us = atomic_exchange_explicit(&c[1], 0, memory_order_relaxed);
    out.max_us = atomic_exchange_explicit(&c[2], 0, memory_order_relaxed);
    out.bytes = atomic_exchange_explicit(&c[3], 0, memory_order_relaxed);
    return out;
}

static _Atomic(log_sink_fn) g_log_sink;

void log_set_sink(log_sink_fn sink) {
    atomic_store(&g_log_sink, sink);
}

void log_msg(const char *fmt, ...) {
    log_sink_fn sink = atomic_load(&g_log_sink);
    if (!sink)
        return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        line[--len] = 0;
    sink(line);
}

void hex20(char buf[41], const uint8_t hash[20]) {
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < 20; i++) {
        buf[i*2]   = h[hash[i]>>4];
        buf[i*2+1] = h[hash[i]&15];
    }
    buf[40] = 0;
}

void hash8(char buf[9], const uint8_t hash[20]) {
    snprintf(buf, 9, "%02x%02x%02x%02x", hash[0], hash[1], hash[2], hash[3]);
}

/* SHA-1 of a 128-bit salt drawn once and the address: the addresses a
   tracker hands out cannot be matched to the tags without the salt. */
void peer_tag(char buf[9], uint32_t ip, uint16_t port) {
    static uint8_t salt[16];
    static _Atomic int salt_state; /* 0 none, 1 being drawn, 2 ready */
    if (atomic_load(&salt_state) != 2) {
        int expected = 0;
        if (atomic_compare_exchange_strong(&salt_state, &expected, 1)) {
            rand_bytes(salt, sizeof(salt));
            atomic_store(&salt_state, 2);
        } else {
            while (atomic_load(&salt_state) != 2) {
            }
        }
    }
    uint8_t bytes[sizeof(salt) + 6];
    memcpy(bytes, salt, sizeof(salt));
    memcpy(bytes + sizeof(salt), &ip, 4);
    memcpy(bytes + sizeof(salt) + 4, &port, 2);
    uint8_t digest[20];
    sha1(bytes, sizeof(bytes), digest);
    snprintf(buf, 9, "%02x%02x%02x%02x", digest[0], digest[1], digest[2], digest[3]);
}

void rand_bytes(uint8_t *buf, size_t n) {
#ifdef __SWITCH__
    extern void randomGet(void *buf, size_t len);
    randomGet(buf, n);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got = 0;
    if (f) { got = fread(buf, 1, n, f); fclose(f); }
    for (size_t i = got; i < n; i++) buf[i] = (uint8_t)(rand() >> 3);
#endif
}
