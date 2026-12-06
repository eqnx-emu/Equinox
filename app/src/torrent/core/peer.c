/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). See peer.h for what Equinox removed.
 */
#include "peer.h"
#include "util.h"
/* bf_set/bf_has come from util.h */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* --- buffered send ---
 * The socket is nonblocking and may accept fewer bytes than offered (kernel
 * socket buffer full); whatever it does not accept immediately is queued in
 * p->sbuf and drained by peer_flush() on POLLOUT. */
static int peer_send_raw(peer_t *p, const uint8_t *data, uint32_t len) {
    if (len > 0)
        p->last_send_ms = now_ms();
    if (p->sbuf_len == 0 && len > 0) {
        ssize_t n = net_send(p->fd, data, len);
        if (n < 0) return 0;
        data += (size_t)n;
        len  -= (uint32_t)n;
    }
    if (len == 0) return 1;
    if ((size_t)p->sbuf_len + len > sizeof(p->sbuf)) {
        log_msg("[peer] send queue overflow (%u+%u)\n", p->sbuf_len, len);
        return 0;
    }
    memcpy(p->sbuf + p->sbuf_len, data, len);
    p->sbuf_len += len;
    return 1;
}

int peer_flush(peer_t *p) {
    if (p->sbuf_len == 0) return 1;
    ssize_t n = net_send(p->fd, p->sbuf, p->sbuf_len);
    if (n < 0) return 0;
    if (n > 0) {
        memmove(p->sbuf, p->sbuf + (size_t)n, p->sbuf_len - (uint32_t)n);
        p->sbuf_len -= (uint32_t)n;
    }
    return 1;
}

/* --- message framing --- */
static int send_msg(peer_t *p, const uint8_t *payload, uint32_t plen) {
    uint8_t hdr[4];
    hdr[0] = (plen>>24)&0xFF;
    hdr[1] = (plen>>16)&0xFF;
    hdr[2] = (plen>> 8)&0xFF;
    hdr[3] = (plen    )&0xFF;
    /* Reserve room for the whole frame up front: several callers ignore
       failures, so a partially queued frame must never reach the wire. */
    if ((size_t)p->sbuf_len + 4 + plen > sizeof(p->sbuf)) {
        if (!peer_flush(p) ||
            (size_t)p->sbuf_len + 4 + plen > sizeof(p->sbuf)) {
            log_msg("[peer] send queue full, dropping frame (%u+%u)\n",
                    p->sbuf_len, 4 + plen);
            p->state = PS_DEAD;
            return 0;
        }
    }
    if (!peer_send_raw(p, hdr, 4)) return 0;
    if (plen > 0) return peer_send_raw(p, payload, plen);
    return 1;
}

static int send_byte_msg(peer_t *p, uint8_t id) {
    return send_msg(p, &id, 1);
}

/* --- allocate --- */
peer_t *peer_create(socket_t fd, struct sockaddr_in addr, const peer_ctx_t *ctx) {
    peer_t *p = (peer_t*)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->fd       = fd;
    p->addr     = addr;
    p->state    = PS_CONNECTING;
    p->am_choked    = 1;
    p->bf_bytes = ctx->bf_bytes;
    p->bitfield = (uint8_t*)calloc(1, ctx->bf_bytes);
    if (!p->bitfield) {
        free(p);
        return NULL;
    }
    p->connect_time_ms = now_ms();
    p->last_recv_ms    = p->connect_time_ms;
    p->last_send_ms    = p->connect_time_ms;
    return p;
}

/* Allocate the receive buffer on first use: dials that never get an answer
   (the common case in a big announce) never pay for it. */
static int peer_rbuf_ensure(peer_t *p) {
    if (!p->rbuf)
        p->rbuf = (uint8_t*)malloc(PEER_RECV_BUFFER_SIZE);
    return p->rbuf != NULL;
}

void peer_destroy(peer_t *p) {
    if (!p) return;
    net_close(p->fd);
    free(p->rbuf);
    free(p->bitfield);
    free(p);
}

/* --- handshake --- */
int peer_connected(peer_t *p, const peer_ctx_t *ctx) {
    uint8_t hs[BT_HANDSHAKE_LEN];
    hs[0] = 19;
    memcpy(hs+1, "BitTorrent protocol", 19);
    memset(hs+20, 0, 8);
    hs[27] = 0x04;  /* reserved bits: the fast extension (BEP 6) only */
    memcpy(hs+28, ctx->info_hash, 20);
    memcpy(hs+48, ctx->peer_id,   20);
    p->state = PS_HANDSHAKE;
    return peer_send_raw(p, hs, BT_HANDSHAKE_LEN);
}

/* --- bitfield / interested --- */
static int peer_send_bitfield(peer_t *p, const uint8_t *bf, uint32_t bf_bytes) {
    uint8_t *buf = (uint8_t*)malloc(1 + bf_bytes);
    if (!buf) return 0;
    buf[0] = MSG_BITFIELD;
    memcpy(buf+1, bf, bf_bytes);
    int r = send_msg(p, buf, 1 + bf_bytes);
    free(buf);
    return r;
}

static int peer_send_interested(peer_t *p) {
    p->am_interested = 1;
    return send_byte_msg(p, MSG_INTERESTED);
}

static uint32_t read_u32(const uint8_t *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | b[3];
}

static void write_u32(uint8_t *b, uint32_t value) {
    b[0] = (uint8_t)(value >> 24); b[1] = (uint8_t)(value >> 16);
    b[2] = (uint8_t)(value >> 8); b[3] = (uint8_t)value;
}

/* The peer is always choked by us (no uploading): a fast-extension peer is
   owed an explicit reject, any other peer just gets no answer. */
static int reject_request(peer_t *p, uint32_t index, uint32_t offset, uint32_t length) {
    if (!p->supports_fast)
        return 1;
    uint8_t msg[13] = {MSG_REJECT_REQUEST};
    write_u32(msg + 1, index); write_u32(msg + 5, offset); write_u32(msg + 9, length);
    return send_msg(p, msg, sizeof(msg));
}

int peer_send_have(peer_t *p, uint32_t index) {
    uint8_t buf[5];
    buf[0] = MSG_HAVE;
    write_u32(buf + 1, index);
    return send_msg(p, buf, sizeof(buf));
}

int peer_send_keepalive(peer_t *p) {
    return send_msg(p, NULL, 0);
}

/* --- request block --- */
static int send_block_msg(peer_t *p, uint8_t id, uint32_t piece,
                          uint32_t offset, uint32_t len) {
    uint8_t buf[13];
    buf[0] = id;
    write_u32(buf + 1, piece);
    write_u32(buf + 5, offset);
    write_u32(buf + 9, len);
    return send_msg(p, buf, sizeof(buf));
}

int peer_request_block(peer_t *p, uint32_t piece, uint32_t offset, uint32_t len) {
    if (p->pipeline_len >= MAX_PIPELINE) return 0;
    if (!send_block_msg(p, MSG_REQUEST, piece, offset, len)) return 0;
    block_req_t *req = &p->pipeline[p->pipeline_len++];
    req->index  = (int)piece;
    req->offset = (int)offset;
    req->length = (int)len;
    req->requested_ms = now_ms();
    return 1;
}

static void remember_dropped(peer_t *p, int index, int offset, int length) {
    int slot = p->recent_dropped_next % RECENT_DROPPED_REQUESTS;
    p->recent_dropped[slot].index = index;
    p->recent_dropped[slot].offset = offset;
    p->recent_dropped[slot].length = length;
    p->recent_dropped[slot].requested_ms = 0;
    p->recent_dropped_next++;
    if (p->recent_dropped_count < RECENT_DROPPED_REQUESTS)
        p->recent_dropped_count++;
}

static int was_recently_dropped(const peer_t *p, int index, int offset,
                                int length) {
    int n = p->recent_dropped_count;
    for (int i = 0; i < n; i++) {
        if (p->recent_dropped[i].index == index &&
            p->recent_dropped[i].offset == offset &&
            p->recent_dropped[i].length == length)
            return 1;
    }
    return 0;
}

int peer_expire_requests(peer_t *p, uint64_t now, uint64_t timeout_ms,
                         void (*on_expired)(void*, const block_req_t*),
                         void *ud) {
    int kept = 0;
    int expired = 0;
    for (int i = 0; i < p->pipeline_len; i++) {
        block_req_t req = p->pipeline[i];
        if (req.requested_ms <= now &&
            now - req.requested_ms >= timeout_ms) {
            remember_dropped(p, req.index, req.offset, req.length);
            if (on_expired)
                on_expired(ud, &req);
            expired++;
            continue;
        }
        p->pipeline[kept++] = req;
    }
    p->pipeline_len = kept;
    if (expired > 0)
        p->last_expiry_ms = now;
    return expired;
}

/* --- recv/dispatch --- */
static int process_handshake(peer_t *p, const peer_ctx_t *ctx) {
    if (p->rbuf_len - p->rbuf_head < BT_HANDSHAKE_LEN) return 0; /* wait */
    uint8_t *hs = p->rbuf + p->rbuf_head;
    if (hs[0] != 19 || memcmp(hs+1, "BitTorrent protocol", 19) != 0) {
        log_msg("[peer] bad handshake\n");
        return -1;
    }
    if (memcmp(hs+28, ctx->info_hash, 20) != 0) {
        log_msg("[peer] info_hash mismatch\n");
        return -1;
    }
    p->supports_fast = (hs[27] & 0x04) != 0;
    /* Consume handshake */
    p->rbuf_head += BT_HANDSHAKE_LEN;
    p->state = PS_ACTIVE;
    p->last_recv_ms = now_ms();
    log_msg("[peer] handshake ok fast=%d\n", p->supports_fast);
    return 1; /* keep processing */
}

/* Exact pipeline admission for MSG_PIECE: index, offset, and length must
   match an outstanding request. Removes the entry only on a full match. */
static int take_pipeline_request(peer_t *p, int piece, int offset, int length,
                                 uint64_t *requested_ms) {
    for (int i = 0; i < p->pipeline_len; i++) {
        if (p->pipeline[i].index == piece &&
            p->pipeline[i].offset == offset &&
            p->pipeline[i].length == length) {
            *requested_ms = p->pipeline[i].requested_ms;
            memmove(&p->pipeline[i], &p->pipeline[i+1],
                    (p->pipeline_len - i - 1) * sizeof(block_req_t));
            p->pipeline_len--;
            return 1;
        }
    }
    return 0;
}

int peer_cancel_block(peer_t *p, uint32_t piece, uint32_t offset,
                      uint32_t len) {
    for (int i = 0; i < p->pipeline_len; ++i) {
        if (p->pipeline[i].index != (int)piece ||
            p->pipeline[i].offset != (int)offset)
            continue;
        if (!send_block_msg(p, MSG_CANCEL, piece, offset, len))
            return 0;
        remember_dropped(p, (int)piece, (int)offset, (int)len);
        memmove(&p->pipeline[i], &p->pipeline[i+1],
                (p->pipeline_len - i - 1) * sizeof(block_req_t));
        p->pipeline_len--;
        return 1;
    }
    return 0;
}

static int process_message(peer_t *p, const peer_ctx_t *ctx,
                           peer_on_block_fn on_block, peer_on_have_fn on_have,
                           void *ud) {
    uint32_t avail = p->rbuf_len - p->rbuf_head;
    if (avail < 4) return 0;
    const uint8_t *base = p->rbuf + p->rbuf_head;
    uint32_t msg_len = read_u32(base);
    if (msg_len > PEER_MAX_MESSAGE) {
        log_msg("[peer] oversized message %u\n", msg_len);
        return -1;
    }
    if (avail < 4 + msg_len) return 0; /* wait */

    const uint8_t *msg = base + 4;
    if (msg_len == 0) {
        /* keepalive */
        p->rbuf_head += 4;
        return 1;
    }
    uint8_t id = msg[0];
    const uint8_t *payload = msg + 1;
    uint32_t plen = msg_len - 1;

    switch (id) {
    case 14: /* have all */
    case 15: /* have none */
        if (!p->supports_fast || plen != 0) return -1;
        memset(p->bitfield, id == 14 ? 255 : 0, p->bf_bytes);
        break;
    case 13: /* suggest piece */
    case 17: /* allowed fast */
        if (!p->supports_fast || plen != 4 || read_u32(payload) >= ctx->num_pieces)
            return -1;
        break;
    case MSG_REQUEST:
    case MSG_CANCEL: {
        if (plen != 12) return -1;
        uint32_t index = read_u32(payload), offset = read_u32(payload + 4);
        uint32_t length = read_u32(payload + 8);
        if (index >= ctx->num_pieces || !ctx->piece_length || !length ||
            length > (1u << 14) || offset >= ctx->piece_length ||
            length > ctx->piece_length - offset ||
            (uint64_t)index * ctx->piece_length + offset + length > ctx->total_length)
            return -1;
        if (id == MSG_REQUEST && !reject_request(p, index, offset, length))
            return -1;
        break;
    }
    case MSG_REJECT_REQUEST:
        if (!p->supports_fast || plen != 12) return -1;
        /* The scheduler expires the request and releases its piece block. */
        for (int i = 0; i < p->pipeline_len; ++i)
            if (p->pipeline[i].index == (int)read_u32(payload) &&
                p->pipeline[i].offset == (int)read_u32(payload + 4) &&
                p->pipeline[i].length == (int)read_u32(payload + 8))
                p->pipeline[i].requested_ms = 0;
        break;
    case MSG_CHOKE:
        p->am_choked = 1;
        break;
    case MSG_UNCHOKE:
        if (p->am_choked)
            log_msg("[peer] unchoked\n");
        p->am_choked = 0;
        break;
    case MSG_HAVE:
        if (plen >= 4) {
            uint32_t idx = read_u32(payload);
            if (idx < ctx->num_pieces && idx/8 < p->bf_bytes)
                bf_set(p->bitfield, idx);
            if (on_have) on_have(ud, idx);
        }
        break;
    case MSG_BITFIELD:
        /* BEP3: bitfield may only be sent right after handshake. We already
           sent ours (+ interested) on handshake completion. Just record what
           pieces the peer has. */
        if (plen <= p->bf_bytes) {
            memcpy(p->bitfield, payload, plen);
        }
        break;
    case MSG_PIECE:
        if (plen >= 8) {
            uint32_t idx = read_u32(payload);
            uint32_t off = read_u32(payload + 4);
            uint32_t blen = plen - 8;
            uint64_t requested_ms = 0;
            /* Only an exact outstanding request reaches accounting and storage.
               Unsolicited or wrong-length PIECE must not allocate piece buffers.
               Late answers to requests we expired or CANCEL'd ourselves are
               dropped silently — striking those would blocklist honest peers. */
            if (!take_pipeline_request(p, (int)idx, (int)off, (int)blen,
                                       &requested_ms)) {
                if (was_recently_dropped(p, (int)idx, (int)off, (int)blen))
                    break;
                /* Mass-expire can still overflow the ring if we refill and
                   drop more than MAX_PIPELINE unique blocks; skip strikes
                   while that flush is in flight. */
                uint64_t now = now_ms();
                if (p->last_expiry_ms && now >= p->last_expiry_ms &&
                    now - p->last_expiry_ms < LATE_PIECE_GRACE_MS)
                    break;
                if (++p->unsolicited_piece_strikes >= MAX_UNSOLICITED_PIECES) {
                    log_msg("[peer] too many unsolicited PIECE frames\n");
                    return -1;
                }
                break;
            }
            p->downloaded += blen;
            p->telemetry_piece_bytes += blen;
            p->last_piece_ms = now_ms();
            /* Latency sample for the matched request. Clamped to >= 1 ms so a
               populated EMA is distinguishable from "no sample yet". */
            if (requested_ms && requested_ms <= p->last_piece_ms) {
                uint32_t latency = (uint32_t)(p->last_piece_ms - requested_ms);
                if (latency == 0)
                    latency = 1;
                p->block_lat_ema_ms = p->block_lat_ema_ms
                    ? (uint32_t)((int32_t)p->block_lat_ema_ms +
                                 ((int32_t)latency -
                                  (int32_t)p->block_lat_ema_ms) * 3 / 10)
                    : latency;
            }
            if (p->timeout_strikes > 0)
                p->timeout_strikes--;
            if (on_block) on_block(ud, idx, off, payload+8, blen);
        }
        break;
    default:
        /* INTERESTED / NOT_INTERESTED, PORT, extension messages: ignored. */
        break;
    }

    p->last_recv_ms = now_ms();
    p->rbuf_head += 4 + msg_len;
    return 1;
}

int peer_process(peer_t *p, const peer_ctx_t *ctx,
                 peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud) {
    if (p->state == PS_HANDSHAKE) {
        int r = process_handshake(p, ctx);
        if (r < 0) return -1;
        if (r > 0) {
            net_set_tcp_receive_buffer(p->fd);
            peer_send_bitfield(p, ctx->our_bf, ctx->bf_bytes);
            peer_send_interested(p);
        }
    }

    while (p->state == PS_ACTIVE) {
        int r = process_message(p, ctx, on_block, on_have, ud);
        if (r < 0) return -1;
        if (r == 0) break;
    }

    /* Fully drained: reset the cursor to the front for free (no copy). */
    if (p->rbuf_head == p->rbuf_len) {
        p->rbuf_head = 0;
        p->rbuf_len  = 0;
    }
    return 0;
}

/* Slide the unconsumed bytes to the front to reclaim the consumed prefix. */
static void peer_rbuf_compact(peer_t *p) {
    if (p->rbuf_head == 0)
        return;
    memmove(p->rbuf, p->rbuf + p->rbuf_head, p->rbuf_len - p->rbuf_head);
    p->rbuf_len -= p->rbuf_head;
    p->rbuf_head = 0;
}

int peer_rbuf_append(peer_t *p, const uint8_t *data, uint32_t len) {
    if (len == 0) return 0;
    if (!peer_rbuf_ensure(p)) return -1;
    if (PEER_RECV_BUFFER_SIZE - p->rbuf_len < len)
        peer_rbuf_compact(p);
    if (len > PEER_RECV_BUFFER_SIZE - p->rbuf_len) {
        log_msg("[peer] recv buffer full\n");
        return -1;
    }
    memcpy(p->rbuf + p->rbuf_len, data, len);
    p->rbuf_len += len;
    return 0;
}

int peer_recv(peer_t *p, const peer_ctx_t *ctx,
              peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud) {
    /* Check connect completion */
    if (p->state == PS_CONNECTING) {
        int err = net_socket_error(p->fd);
        if (err) {
            log_msg("[peer] connect failed (%d)\n", err);
            return -1;
        }
        if (!peer_connected(p, ctx)) return -1;
        /* Don't try to read yet */
        return 0;
    }

    if (!peer_rbuf_ensure(p)) return -1;

    for (;;) {
        if (peer_process(p, ctx, on_block, on_have, ud) < 0)
            return -1;

        if (p->rbuf_len == PEER_RECV_BUFFER_SIZE) {
            /* Tail is full but a partial message sits past rbuf_head; slide it
               to the front, then retry. */
            peer_rbuf_compact(p);
            if (p->rbuf_len == PEER_RECV_BUFFER_SIZE) {
                log_msg("[peer] recv buffer full\n");
                return -1;
            }
        }
        int n = net_recv(p->fd, p->rbuf + p->rbuf_len,
                         PEER_RECV_BUFFER_SIZE - p->rbuf_len);
        if (n < 0)
            return net_would_block() ? 0 : -1;
        if (n == 0) return -1; /* EOF */
        p->rbuf_len += (uint32_t)n;
    }
}
