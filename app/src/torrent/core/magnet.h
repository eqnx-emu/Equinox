/*
 * Equinox. Magnet links (BEP 9 URI scheme): the info hash, the display name,
 * the trackers and the direct peers (x.pe). Nothing here talks to the network.
 */
#pragma once

#include "metainfo.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAGNET_MAX_URI   (16 * 1024)
#define MAGNET_MAX_PEERS 16

typedef struct {
    uint8_t  info_hash[20];
    char     name[MAX_NAME_LEN]; /* dn, or empty */
    uint32_t num_trackers;       /* http, https and udp only */
    char     trackers[MAX_TRACKERS][512];
    uint32_t num_peers;          /* x.pe written as an IPv4 address and a port */
    uint8_t  peers[MAGNET_MAX_PEERS * 6]; /* compact: address and port, big endian */
} magnet_t;

/* 1 when uri is a magnet link with a BitTorrent v1 info hash (40 hex digits or
   32 base32 characters). Trackers of other schemes, peers given by host name
   and unknown parameters are left out. */
int magnet_parse(const char *uri, magnet_t *out);

/* "a.b.c.d:port" as 6 compact bytes. 1 on success. */
int magnet_parse_peer(const char *text, uint8_t compact[6]);

#ifdef __cplusplus
}
#endif
