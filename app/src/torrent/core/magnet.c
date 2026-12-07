/* Equinox. See magnet.h. */
#include "magnet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int base32_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '2' && c <= '7') return c - '2' + 26;
    return -1;
}

static int parse_hash(const char *text, size_t len, uint8_t hash[20]) {
    if (len == 40) {
        for (int i = 0; i < 20; i++) {
            int high = hex_value(text[i * 2]), low = hex_value(text[i * 2 + 1]);
            if (high < 0 || low < 0) return 0;
            hash[i] = (uint8_t)(high << 4 | low);
        }
        return 1;
    }
    if (len == 32) {
        uint32_t bits = 0;
        int count = 0, at = 0;
        for (int i = 0; i < 32; i++) {
            int value = base32_value(text[i]);
            if (value < 0) return 0;
            bits = bits << 5 | (uint32_t)value;
            count += 5;
            if (count >= 8) {
                count -= 8;
                hash[at++] = (uint8_t)(bits >> count);
            }
        }
        return at == 20;
    }
    return 0;
}

/* Percent-decodes value[0..len) into out; '+' stays a plus. 0 when it does
   not fit or holds a NUL or a control character. */
static int decode(const char *value, size_t len, char *out, size_t out_size) {
    size_t at = 0;
    for (size_t i = 0; i < len; i++) {
        int c = (unsigned char)value[i];
        if (c == '%' && i + 2 < len && hex_value(value[i + 1]) >= 0 &&
            hex_value(value[i + 2]) >= 0) {
            c = hex_value(value[i + 1]) << 4 | hex_value(value[i + 2]);
            i += 2;
        }
        if (c < 0x20 || c == 0x7f || at + 1 >= out_size) return 0;
        out[at++] = (char)c;
    }
    out[at] = 0;
    return 1;
}

int magnet_parse_peer(const char *text, uint8_t compact[6]) {
    unsigned a, b, c, d, port;
    char tail;
    if (sscanf(text, "%3u.%3u.%3u.%3u:%5u%c", &a, &b, &c, &d, &port, &tail) != 5 ||
        a > 255 || b > 255 || c > 255 || d > 255 || port < 2 || port > 65535)
        return 0;
    compact[0] = (uint8_t)a;
    compact[1] = (uint8_t)b;
    compact[2] = (uint8_t)c;
    compact[3] = (uint8_t)d;
    compact[4] = (uint8_t)(port >> 8);
    compact[5] = (uint8_t)port;
    return 1;
}

static int same_key(const char *key, size_t len, const char *name) {
    return strlen(name) == len && strncmp(key, name, len) == 0;
}

int magnet_parse(const char *uri, magnet_t *out) {
    memset(out, 0, sizeof(*out));
    if (!uri) return 0;
    const size_t total = strnlen(uri, MAGNET_MAX_URI + 1);
    if (total > MAGNET_MAX_URI || strncmp(uri, "magnet:?", 8) != 0) return 0;

    int have_hash = 0;
    char value[512];
    const char *at = uri + 8, *end = uri + total;
    while (at < end) {
        const char *stop = memchr(at, '&', (size_t)(end - at));
        if (!stop) stop = end;
        const char *equals = memchr(at, '=', (size_t)(stop - at));
        if (equals) {
            const size_t key_len = (size_t)(equals - at);
            const char *raw = equals + 1;
            const size_t raw_len = (size_t)(stop - raw);
            if (same_key(at, key_len, "xt")) {
                /* Several xt may come (v1 and v2): the first btih is taken. */
                if (!have_hash && raw_len > 9 && strncmp(raw, "urn:btih:", 9) == 0 &&
                    parse_hash(raw + 9, raw_len - 9, out->info_hash))
                    have_hash = 1;
            } else if (same_key(at, key_len, "dn")) {
                if (!out->name[0] && !decode(raw, raw_len, out->name, sizeof(out->name)))
                    out->name[0] = 0;
            } else if (same_key(at, key_len, "tr") ||
                       (key_len > 3 && strncmp(at, "tr.", 3) == 0)) {
                if (out->num_trackers < MAX_TRACKERS && decode(raw, raw_len, value, sizeof(value)) &&
                    (strncmp(value, "http://", 7) == 0 || strncmp(value, "https://", 8) == 0 ||
                     strncmp(value, "udp://", 6) == 0)) {
                    int known = 0;
                    for (uint32_t i = 0; i < out->num_trackers; i++)
                        known = known || strcmp(out->trackers[i], value) == 0;
                    if (!known) strcpy(out->trackers[out->num_trackers++], value);
                }
            } else if (same_key(at, key_len, "x.pe")) {
                uint8_t compact[6];
                if (out->num_peers < MAGNET_MAX_PEERS && decode(raw, raw_len, value, sizeof(value)) &&
                    magnet_parse_peer(value, compact)) {
                    int known = 0;
                    for (uint32_t i = 0; i < out->num_peers; i++)
                        known = known || memcmp(out->peers + i * 6, compact, 6) == 0;
                    if (!known) memcpy(out->peers + 6 * out->num_peers++, compact, 6);
                }
            }
        }
        at = stop + 1;
    }
    return have_hash;
}
