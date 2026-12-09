/*
 * Peer wire protocol (BEP 3, the fast extension, BEP 10 with ut_pex and MSE),
 * ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). Equinox removed ut_holepunch, and answers MSE on accepted
 * connections too.
 */
#pragma once
#include "net.h"
#include "mse.h"
#include <stdint.h>
#include <stddef.h>

/*
 * Memory caps. The Switch has little RAM to spare next to the stream, so the
 * buffers stay far below PiPEnx (256 requests, 256 KiB + 64 KiB per peer).
 * A peer costs sizeof(peer_t), ~36 KiB, plus PEER_RECV_BUFFER_SIZE once it
 * answers: ~100 KiB, ~9.6 MiB for MAX_PEERS.
 */
#define MAX_PEERS      96
/* Requests in flight per peer: 32 x 16 KiB = 512 KiB. */
#define MAX_PIPELINE   32
/* Largest message a peer may send: a PIECE is 16 KiB + 13, a BITFIELD
   num_pieces / 8 + 5 (so up to ~500k pieces fit). */
#define PEER_MAX_MESSAGE (64 * 1024)
#define PEER_RECV_BUFFER_SIZE (PEER_MAX_MESSAGE + 4) /* max payload + length */
/* Our own queued messages: requests, HAVEs, the BITFIELD and one PIECE. */
#define PEER_SEND_BUFFER_SIZE (32 * 1024)
/* Requests a peer may queue with us while it is unchoked. */
#define PEER_UPLOAD_QUEUE 64

/* Disconnect after this many unsolicited / wrong-length PIECE frames. */
#define MAX_UNSOLICITED_PIECES 8
/* Remember recently expired/cancelled requests so their late PIECE frames
   are dropped without a strike. Sized to MAX_PIPELINE so a mass-expire of a
   full in-flight window still matches late answers. */
#define RECENT_DROPPED_REQUESTS MAX_PIPELINE
/* After we expire requests, unmatched PIECE is assumed late — not probing —
   for this long. Keep equal to REQUEST_TIMEOUT_MS in torrent.c. */
#define LATE_PIECE_GRACE_MS 15000
#define BT_HANDSHAKE_LEN 68

/* Transport (BEP 29). A peer is dialed over TCP; uTP (UDP) is the fallback
   for a dial that never connects, and peers may also dial us over uTP. The
   wire protocol and MSE on top are the same for both. */
#define TRANSPORT_TCP 0
#define TRANSPORT_UTP 1
/* libutp's socket (extern/libutp/utp.h). */
struct UTPSocket;

/* BT message IDs */
#define MSG_CHOKE        0
#define MSG_UNCHOKE      1
#define MSG_INTERESTED   2
#define MSG_NOT_INTEREST 3
#define MSG_HAVE         4
#define MSG_BITFIELD     5
#define MSG_REQUEST      6
#define MSG_PIECE        7
#define MSG_CANCEL       8
#define MSG_PORT         9
#define MSG_REJECT_REQUEST 16
#define MSG_EXTENDED    20

/* BEP 10 extension IDs (our mapping) */
#define EXT_HANDSHAKE_ID  0
#define EXT_PEX_ID        1

typedef enum {
    PS_CONNECTING = 0,
    PS_MSE,        /* MSE handshake in progress */
    PS_HANDSHAKE,
    PS_ACTIVE,
    PS_DEAD
} peer_state_t;

typedef struct {
    int          index;   /* piece */
    int          offset;  /* byte offset within piece */
    int          length;  /* block size */
    uint64_t     requested_ms;
} block_req_t;

typedef struct peer {
    socket_t     fd;             /* TRANSPORT_TCP only */
    peer_state_t state;
    int              transport;  /* TRANSPORT_TCP or TRANSPORT_UTP */
    /* The libutp socket of a uTP peer. NULL once libutp has destroyed it. */
    struct UTPSocket *us;
    peer_state_t dead_from; /* uTP: its state when a callback killed it */

    struct sockaddr_in addr;

    /* Send/recv buffers. rbuf is a linear buffer with a read cursor: valid
       unprocessed bytes are rbuf[rbuf_head .. rbuf_len). Consuming a message
       advances rbuf_head instead of memmoving the tail to the front, so the
       common case costs no copy. The tail is compacted to the front only when
       it runs out of room (see peer_recv).
       Heap-allocated (PEER_RECV_BUFFER_SIZE) on first receive rather than
       embedded, so the many dials that fail never pay for it. */
    uint8_t *rbuf;
    uint32_t rbuf_head;
    uint32_t rbuf_len;
    uint8_t  sbuf[PEER_SEND_BUFFER_SIZE];
    uint32_t sbuf_len;
    int supports_fast;
    /* The PIECE payload queued in sbuf is sbuf[upload_start .. upload_end):
       counted as uploaded as it leaves. */
    uint32_t upload_start, upload_end;
    block_req_t uploads[PEER_UPLOAD_QUEUE];
    uint32_t upload_count;
    uint32_t missing_uploads;
    uint64_t uploaded;
    uint64_t upload_requests, upload_rejected;
    uint64_t *uploaded_total;

    int private_torrent;
    int upload_only;
    int remote_upload_only;

    /* BT state */
    int      am_choked;
    int      am_interested;
    int      peer_choked;
    int      peer_interested;
    int      handshake_sent;

    uint8_t *bitfield;
    uint32_t bf_bytes;

    /* Pending requests */
    block_req_t pipeline[MAX_PIPELINE];
    int         pipeline_len;

    /* Ring of requests we retired ourselves (expire / CANCEL). A matching
       late PIECE is discarded without counting toward unsolicited strikes. */
    block_req_t recent_dropped[RECENT_DROPPED_REQUESTS];
    int         recent_dropped_next;
    int         recent_dropped_count;

    uint64_t connect_time_ms;
    uint64_t last_recv_ms;
    uint64_t last_send_ms;
    uint64_t last_piece_ms;
    uint64_t downloaded;

    /* BEP 5: the DHT bit of its handshake, and the UDP port of its DHT node
       from a PORT message (host order, 0 = none; torrent.c takes it). */
    int      supports_dht;
    uint16_t dht_port;
    uint8_t  dht_port_seen; /* only its first PORT counts */

    /* BEP 10 */
    int      supports_ext;
    uint8_t  peer_ext_pex;    /* the peer's id for ut_pex, 0 = none */
    uint16_t listen_port;     /* "p" of its extension handshake, host order */

    /* Accepted from the listener rather than dialed. */
    int      incoming;
    /* Where its address came from (PEER_FROM_* in torrent.c), for the log. */
    uint8_t  origin;

    /* Request scheduler health (single-owner torrent thread). */
    uint64_t request_cooldown_until_ms;
    /* Download-rate estimate driving the adaptive request pipeline.
       dl_rate_bps is an EMA of bytes/sec sampled once per second by the
       torrent loop from the cumulative `downloaded` counter;
       rate_last_downloaded is the previous sample's snapshot. */
    uint64_t dl_rate_bps;
    uint64_t rate_last_downloaded;
    /* EMA of block round-trip latency (request sent -> piece received), ms.
       Feeds the adaptive hedge threshold. 0 until the first block arrives;
       never returns to 0 afterwards. */
    uint32_t block_lat_ema_ms;
    uint64_t telemetry_piece_bytes;
    uint32_t timeout_strikes;
    /* PIECE frames that did not match an outstanding request (index, offset,
       length). Excess disconnects the peer so a malicious sender cannot keep
       probing without cost. */
    uint32_t unsolicited_piece_strikes;
    /* Last time any of this peer's requests expired; gates window-binding
       growth in sample_peer_rates and the late-PIECE strike grace. */
    uint64_t last_expiry_ms;
    uint32_t telemetry_expired_requests;
    uint32_t telemetry_hedged_requests;
    uint32_t telemetry_cancelled_requests;
    uint32_t telemetry_released_requests;

    /* MSE. mse_enabled: a dialed peer starts with the encrypted handshake.
       mse_active: done, every byte both ways goes through RC4. */
    int          mse_enabled;
    int          mse_active;
    mse_client_t mse;

    /* Why it ended before PS_ACTIVE, as peer.c saw it (PEER_FAIL_*), for
       the log. fail_err: the socket error; fail_step: the MSE state before
       the feed that failed. */
    int          fail;
    int          fail_err;
    int          fail_step;
} peer_t;

enum {
    PEER_FAIL_NONE = 0,
    PEER_FAIL_CONNECT,    /* the connect: fail_err says why */
    PEER_FAIL_EOF,        /* the peer closed */
    PEER_FAIL_RECV,       /* a receive error, a reset most often */
    PEER_FAIL_MSE,        /* MSE did not frame */
    PEER_FAIL_HANDSHAKE,  /* not a BitTorrent handshake */
    PEER_FAIL_INFO_HASH,  /* the handshake of another torrent */
    PEER_FAIL_COUNT
};

typedef struct {
    const uint8_t *info_hash;
    const uint8_t *peer_id;
    uint32_t       num_pieces;
    uint32_t       bf_bytes;   /* (num_pieces+7)/8 */
    const uint8_t *our_bf;    /* the pieces we can upload */
    const uint8_t *have_bf;   /* the pieces we verified, uploadable or not */
    uint16_t       listen_port;
    /* Our DHT node's UDP port: the DHT bit of the handshake and a PORT
       message to peers that set theirs. 0 = no DHT (private torrent, or the
       DHT is off): neither, and their PORT is ignored. */
    uint16_t       dht_port;
    uint32_t       piece_length;
    uint64_t       total_length;
    int            use_mse;   /* dial with the MSE handshake */
    int            private_torrent;
    int            upload_only;
    uint64_t      *uploaded_total;
    /* ut_pex "added": compact IPv4 + port, `count` of them. */
    void (*on_pex)(void *user, peer_t *source, const uint8_t *compact,
                   uint32_t count);
    void *pex_user;
} peer_ctx_t;

/* Allocate/free a peer slot around an already connecting (or accepted)
   socket. peer_destroy closes it. peer_create_utp wraps a libutp socket. */
peer_t *peer_create(socket_t fd, struct sockaddr_in addr,
                    const peer_ctx_t *ctx);
peer_t *peer_create_utp(struct UTPSocket *us, struct sockaddr_in addr,
                        const peer_ctx_t *ctx);
void    peer_destroy(peer_t *p);

/* Transport connect completed: send pubA (MSE) or our handshake. An accepted
   peer instead waits for the first bytes: a BT handshake is answered in the
   clear, anything else as MSE. Returns 0 on send failure (peer is dead). */
int peer_connected(peer_t *p, const peer_ctx_t *ctx);

typedef void (*peer_on_block_fn)(void *ud, uint32_t idx, uint32_t off,
                                 const uint8_t *data, uint32_t len);
typedef void (*peer_on_have_fn)(void *ud, uint32_t idx);

/*
 * Called when the socket is readable: drain it and dispatch messages.
 * Returns:
 *   0 = ok
 *  -1 = peer dead (close & destroy)
 */
int peer_recv(peer_t *p, const peer_ctx_t *ctx,
              peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud);

/*
 * Run the receive state machine over bytes already sitting in rbuf (the
 * socket-free core of peer_recv; tests feed it with peer_rbuf_append).
 * Returns 0 ok, -1 dead.
 */
int peer_process(peer_t *p, const peer_ctx_t *ctx,
                 peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud);

/*
 * Append bytes into rbuf, compacting it as needed. Returns 0 on success, -1
 * if they do not fit (the peer must be dropped).
 */
int peer_rbuf_append(peer_t *p, const uint8_t *data, uint32_t len);

/*
 * Queue a block request.  Returns 0 if pipeline full.
 */
int peer_request_block(peer_t *p, uint32_t piece, uint32_t offset, uint32_t len);
int peer_cancel_block(peer_t *p, uint32_t piece, uint32_t offset, uint32_t len);

/* Drop requests a peer has not answered before the deadline. */
int peer_expire_requests(peer_t *p, uint64_t now, uint64_t timeout_ms,
                         void (*on_expired)(void*, const block_req_t*),
                         void *ud);

/* Flush any queued sends */
int peer_flush(peer_t *p);

/* Send HAVE for a newly verified piece */
int peer_send_have(peer_t *p, uint32_t index);

/* BT keepalive (length-prefixed empty message) */
int peer_send_keepalive(peer_t *p);

int peer_set_interested(peer_t *p, int interested);
int peer_set_choked(peer_t *p, int choked);
/* Send the first queued request of an unchoked peer when sbuf is empty and
   it fits `budget` (bytes, lowered by what is sent). read_block fills `out`
   and returns 1, or 0 to reject the request. Returns 0 when the peer died. */
int peer_upload(peer_t *p, const peer_ctx_t *ctx,
                int (*read_block)(void *, uint32_t, uint32_t, uint8_t *, uint32_t),
                void *user, uint32_t *budget);

int peer_send_ext_handshake(peer_t *p, uint16_t listen_port);
/* ut_pex with `cnt` compact peers as "added". */
int peer_send_pex(peer_t *p, const uint8_t *compact6, uint32_t cnt);
