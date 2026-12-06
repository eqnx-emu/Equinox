/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). See util.h for what Equinox changed.
 */
#include "util.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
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
