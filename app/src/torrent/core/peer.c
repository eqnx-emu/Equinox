/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). See peer.h for what Equinox changed.
 */
#include "peer.h"
#include "bencode.h"
#include "client_identity.h"
#include "util.h"
#include "utp.h"
/* bf_set/bf_has come from util.h */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Write to the peer's transport: the TCP socket, or libutp, which takes what
   its send window allows. */
static ssize_t transport_write(peer_t *p, const uint8_t *data, uint32_t len) {
    if (p->transport == TRANSPORT_UTP) {
        if (!p->us) return -1;
        return utp_write(p->us, (void*)(uintptr_t)data, len);
    }
    return net_send(p->fd, data, len);
}

/* --- buffered send ---
 * The transport may accept fewer bytes than offered (socket buffer or uTP
 * window full); whatever it does not accept immediately is queued in p->sbuf
 * and drained by peer_flush(): on POLLOUT for TCP, on UTP_STATE_WRITABLE for
 * uTP. */
static int peer_send_plain(peer_t *p, const uint8_t *data, uint32_t len) {
    if (p->sbuf_len == 0 && len > 0) {
        ssize_t n = transport_write(p, data, len);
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

/* Once the MSE handshake is done every byte we send is RC4-encrypted; the
   handshake's own bytes go out before mse_active is set. */
static int peer_send_raw(peer_t *p, const uint8_t *data, uint32_t len) {
    if (len > 0)
        p->last_send_ms = now_ms();
    if (!p->mse_active || len == 0)
        return peer_send_plain(p, data, len);
    uint8_t enc[1024];
    while (len > 0) {
        uint32_t chunk = len > sizeof(enc) ? (uint32_t)sizeof(enc) : len;
        rc4_crypt(&p->mse.send_rc4, data, enc, chunk);
        if (!peer_send_plain(p, enc, chunk))
            return 0;
        data += chunk;
        len  -= chunk;
    }
    return 1;
}

int peer_flush(peer_t *p) {
    if (p->sbuf_len == 0) return 1;
    ssize_t n = transport_write(p, p->sbuf, p->sbuf_len);
    if (n < 0) return 0;
    if (n > 0) {
        uint32_t sent = (uint32_t)n;
        if (p->upload_end) {
            uint32_t end = sent < p->upload_end ? sent : p->upload_end;
            if (end > p->upload_start) {
                uint32_t payload = end - p->upload_start;
                p->uploaded += payload;
                if (p->uploaded_total) *p->uploaded_total += payload;
            }
            p->upload_start = sent < p->upload_start ? p->upload_start - sent : 0;
            p->upload_end = sent < p->upload_end ? p->upload_end - sent : 0;
        }
        memmove(p->sbuf, p->sbuf + (size_t)n, p->sbuf_len - sent);
        p->sbuf_len -= sent;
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
static peer_t *peer_alloc(struct sockaddr_in addr, const peer_ctx_t *ctx) {
    peer_t *p = (peer_t*)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->fd       = INVALID_SOCK;
    p->addr     = addr;
    p->state    = PS_CONNECTING;
    p->dead_from = PS_DEAD;
    p->am_choked    = 1;
    p->peer_choked  = 1;
    p->bf_bytes = ctx->bf_bytes;
    p->bitfield = (uint8_t*)calloc(1, ctx->bf_bytes);
    if (!p->bitfield) {
        free(p);
        return NULL;
    }
    p->connect_time_ms = now_ms();
    p->last_recv_ms    = p->connect_time_ms;
    p->last_send_ms    = p->connect_time_ms;
    p->mse_enabled     = ctx->use_mse;
    p->private_torrent = ctx->private_torrent;
    p->upload_only     = ctx->upload_only;
    p->uploaded_total  = ctx->uploaded_total;
    return p;
}

peer_t *peer_create(socket_t fd, struct sockaddr_in addr, const peer_ctx_t *ctx) {
    peer_t *p = peer_alloc(addr, ctx);
    if (!p) return NULL;
    p->transport = TRANSPORT_TCP;
    p->fd        = fd;
    return p;
}

peer_t *peer_create_utp(struct UTPSocket *us, struct sockaddr_in addr,
                        const peer_ctx_t *ctx) {
    peer_t *p = peer_alloc(addr, ctx);
    if (!p) return NULL;
    p->transport = TRANSPORT_UTP;
    p->us        = us;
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
    if (p->transport == TRANSPORT_UTP) {
        /* libutp owns the socket and frees it on UTP_STATE_DESTROYING: detach
           so no late callback reaches this peer, then close gracefully. */
        if (p->us) {
            utp_set_userdata(p->us, NULL);
            utp_close(p->us);
        }
    } else {
        net_close(p->fd);
    }
    free(p->rbuf);
    free(p->bitfield);
    free(p);
}

/* --- handshake --- */
static void build_handshake(uint8_t hs[BT_HANDSHAKE_LEN], const peer_ctx_t *ctx) {
    hs[0] = 19;
    memcpy(hs+1, "BitTorrent protocol", 19);
    memset(hs+20, 0, 8);
    hs[25] = 0x10;  /* the extension protocol (BEP 10) */
    hs[27] = 0x04;  /* the fast extension (BEP 6) */
    if (ctx->dht_port)
        hs[27] |= 0x01; /* a DHT node (BEP 5) */
    memcpy(hs+28, ctx->info_hash, 20);
    memcpy(hs+48, ctx->peer_id,   20);
}

static int peer_send_handshake(peer_t *p, const peer_ctx_t *ctx) {
    uint8_t hs[BT_HANDSHAKE_LEN];
    build_handshake(hs, ctx);
    p->handshake_sent = 1;
    return peer_send_raw(p, hs, BT_HANDSHAKE_LEN);
}

int peer_connected(peer_t *p, const peer_ctx_t *ctx) {
    p->state = PS_HANDSHAKE;
    if (p->incoming)
        return 1;  /* the first bytes say whether it speaks MSE */
    if (p->mse_enabled) {
        /* pubA, with our BT handshake kept to ride inside the encrypted
           request. */
        uint8_t priv[MSE_DH_LEN];
        mse_dh_private(priv);
        uint8_t ia[BT_HANDSHAKE_LEN];
        build_handshake(ia, ctx);
        uint8_t out[MSE_DH_LEN];
        size_t produced = 0;
        if (mse_client_start(&p->mse, ctx->info_hash, priv, NULL, 0,
                             ia, BT_HANDSHAKE_LEN, out, sizeof(out),
                             &produced) != MSE_CONTINUE)
            return 0;
        p->state = PS_MSE;
        p->handshake_sent = 1;
        return peer_send_raw(p, out, (uint32_t)produced);
    }
    return peer_send_handshake(p, ctx);
}

/* --- BEP 10 --- */
int peer_send_ext_handshake(peer_t *p, uint16_t listen_port) {
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "%c%cd1:md%se1:pi%ue11:upload_onlyi%de1:v%u:%se",
                     MSG_EXTENDED, EXT_HANDSHAKE_ID,
                     p->private_torrent ? "" : "6:ut_pexi1e",
                     (unsigned)listen_port, p->upload_only,
                     (unsigned)(sizeof(TORRENT_USER_AGENT) - 1), TORRENT_USER_AGENT);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return 0;
    return send_msg(p, (const uint8_t*)buf, (uint32_t)n);
}

static void parse_ext_handshake(peer_t *p, const uint8_t *data, uint32_t len) {
    const char *d = (const char*)data;
    const char *end = d + len;
    if (d >= end || *d != 'd') return;
    be_node_t node;
    if (be_dict_get(d, end, "upload_only", 11, &node) && node.type == BE_INT &&
        (node.ival == 0 || node.ival == 1))
        p->remote_upload_only = (int)node.ival;
    if (be_dict_get(d, end, "p", 1, &node) && node.type == BE_INT &&
        node.ival > 0 && node.ival <= 65535)
        p->listen_port = (uint16_t)node.ival;
    be_node_t m;
    if (be_dict_get(d, end, "m", 1, &m) && m.type == BE_DICT &&
        be_dict_get(m.buf, m.buf + m.raw_len, "ut_pex", 6, &node) &&
        node.type == BE_INT && node.ival >= 0 && node.ival <= 255)
        p->peer_ext_pex = (uint8_t)node.ival;
}

static void parse_pex(peer_t *p, const peer_ctx_t *ctx, const uint8_t *data,
                      uint32_t len) {
    const char *d = (const char*)data;
    const char *end = d + len;
    be_node_t added;
    if (ctx->on_pex && d < end && *d == 'd' &&
        be_dict_get(d, end, "added", 5, &added) && added.type == BE_STR &&
        added.slen >= 6)
        ctx->on_pex(ctx->pex_user, p, (const uint8_t*)added.sval,
                    (uint32_t)(added.slen / 6));
}

int peer_send_pex(peer_t *p, const uint8_t *compact6, uint32_t cnt) {
    if (p->private_torrent || !p->peer_ext_pex || cnt == 0) return 1;
    uint8_t buf[2 + 64 + 32 * 7];
    if (cnt > 32) cnt = 32;
    size_t off = 0;
    buf[off++] = MSG_EXTENDED;
    buf[off++] = p->peer_ext_pex;
    off += (size_t)snprintf((char*)buf + off, sizeof(buf) - off, "d5:added%u:", cnt * 6);
    memcpy(buf + off, compact6, cnt * 6);
    off += cnt * 6;
    off += (size_t)snprintf((char*)buf + off, sizeof(buf) - off, "7:added.f%u:", cnt);
    memset(buf + off, 0, cnt);
    off += cnt;
    buf[off++] = 'e';
    return send_msg(p, buf, (uint32_t)off);
}

/* --- bitfield / interested / choke --- */
static int peer_send_bitfield(peer_t *p, const uint8_t *bf, uint32_t bf_bytes) {
    uint8_t *buf = (uint8_t*)malloc(1 + bf_bytes);
    if (!buf) return 0;
    buf[0] = MSG_BITFIELD;
    memcpy(buf+1, bf, bf_bytes);
    int r = send_msg(p, buf, 1 + bf_bytes);
    free(buf);
    return r;
}

int peer_set_interested(peer_t *p, int interested) {
    interested = !!interested;
    if (p->am_interested == interested) return 1;
    if (!send_byte_msg(p, interested ? MSG_INTERESTED : MSG_NOT_INTEREST)) return 0;
    p->am_interested = interested;
    return 1;
}

static uint32_t read_u32(const uint8_t *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | b[3];
}

static void write_u32(uint8_t *b, uint32_t value) {
    b[0] = (uint8_t)(value >> 24); b[1] = (uint8_t)(value >> 16);
    b[2] = (uint8_t)(value >> 8); b[3] = (uint8_t)value;
}

static int send_block_msg(peer_t *p, uint8_t id, uint32_t piece,
                          uint32_t offset, uint32_t len) {
    uint8_t buf[13];
    buf[0] = id;
    write_u32(buf + 1, piece);
    write_u32(buf + 5, offset);
    write_u32(buf + 9, len);
    return send_msg(p, buf, sizeof(buf));
}

/* A fast peer gets an explicit reject; any other is choked and unchoked,
   which drops every request it had queued. */
static int reject_upload(peer_t *p, uint32_t index, uint32_t offset, uint32_t length) {
    ++p->upload_rejected;
    if (!p->supports_fast)
        return peer_set_choked(p, 1) && peer_set_choked(p, 0);
    return send_block_msg(p, MSG_REJECT_REQUEST, index, offset, length);
}

int peer_set_choked(peer_t *p, int choked) {
    choked = !!choked;
    if (p->peer_choked == choked) return 1;
    if (!send_byte_msg(p, choked ? MSG_CHOKE : MSG_UNCHOKE)) return 0;
    p->peer_choked = choked;
    if (choked) {
        if (p->supports_fast)
            for (uint32_t i = 0; i < p->upload_count; ++i) {
                block_req_t *r = &p->uploads[i];
                if (!send_block_msg(p, MSG_REJECT_REQUEST, (uint32_t)r->index,
                                    (uint32_t)r->offset, (uint32_t)r->length))
                    return 0;
            }
        p->upload_count = 0;
    }
    return 1;
}

int peer_upload(peer_t *p, const peer_ctx_t *ctx,
                int (*read_block)(void *, uint32_t, uint32_t, uint8_t *, uint32_t),
                void *user, uint32_t *budget) {
    if (p->peer_choked || !p->upload_count || p->upload_end || p->sbuf_len)
        return 1;
    block_req_t req = p->uploads[0];
    if ((uint32_t)req.length > *budget) return 1;
    memmove(p->uploads, p->uploads + 1, (--p->upload_count) * sizeof(req));
    /* The frame is built in the empty sbuf: the block is read straight into
       it, and RC4 runs in place. */
    uint8_t *frame = p->sbuf;
    if (!ctx->our_bf || !bf_has(ctx->our_bf, (uint32_t)req.index) ||
        !read_block(user, (uint32_t)req.index, (uint32_t)req.offset,
                    frame + 13, (uint32_t)req.length))
        return reject_upload(p, (uint32_t)req.index, (uint32_t)req.offset,
                             (uint32_t)req.length);
    write_u32(frame, 9 + (uint32_t)req.length);
    frame[4] = MSG_PIECE;
    write_u32(frame + 5, (uint32_t)req.index);
    write_u32(frame + 9, (uint32_t)req.offset);
    uint32_t size = 13 + (uint32_t)req.length;
    if (p->mse_active) rc4_crypt(&p->mse.send_rc4, frame, frame, size);
    p->sbuf_len = size;
    p->upload_start = 13;
    p->upload_end = size;
    p->last_send_ms = now_ms();
    *budget -= (uint32_t)req.length;
    return peer_flush(p);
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
        p->fail = PEER_FAIL_HANDSHAKE;
        return -1;
    }
    if (memcmp(hs+28, ctx->info_hash, 20) != 0) {
        p->fail = PEER_FAIL_INFO_HASH;
        return -1;
    }
    p->supports_ext = (hs[25] & 0x10) != 0;
    p->supports_fast = (hs[27] & 0x04) != 0;
    p->supports_dht = (hs[27] & 0x01) != 0;
    /* Consume handshake */
    p->rbuf_head += BT_HANDSHAKE_LEN;
    p->state = PS_ACTIVE;
    p->last_recv_ms = now_ms();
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

/* A REQUEST or CANCEL from the peer, already checked against the torrent. */
static int peer_requested(peer_t *p, const peer_ctx_t *ctx, uint8_t id,
                          uint32_t index, uint32_t offset, uint32_t length) {
    if (id == MSG_CANCEL) {
        for (uint32_t i = 0; i < p->upload_count; ++i) {
            block_req_t *r = &p->uploads[i];
            if ((uint32_t)r->index == index && (uint32_t)r->offset == offset &&
                (uint32_t)r->length == length) {
                if (p->supports_fast && !reject_upload(p, index, offset, length))
                    return -1;
                memmove(r, r + 1, (--p->upload_count - i) * sizeof(*r));
                break;
            }
        }
        return 1;
    }
    ++p->upload_requests;
    if (p->peer_choked) {
        /* Only a fast peer is owed an answer. */
        if (p->supports_fast && !reject_upload(p, index, offset, length))
            return -1;
    } else if (!ctx->our_bf || !bf_has(ctx->our_bf, index)) {
        /* Asking for what we never had, again and again. A piece that left
           the seed cache was announced: only refused. */
        if ((!ctx->have_bf || !bf_has(ctx->have_bf, index)) &&
            ++p->missing_uploads > 16)
            return -1;
        if (!reject_upload(p, index, offset, length))
            return -1;
    } else if (p->upload_count == PEER_UPLOAD_QUEUE) {
        if (!peer_set_choked(p, 1)) return -1;
        if (p->supports_fast && !reject_upload(p, index, offset, length))
            return -1;
    } else {
        p->missing_uploads = 0;
        p->uploads[p->upload_count++] = (block_req_t){
            (int)index, (int)offset, (int)length, 0};
    }
    return 1;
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
        if (peer_requested(p, ctx, id, index, offset, length) < 0)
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
    case MSG_INTERESTED:
        p->peer_interested = 1;
        break;
    case MSG_NOT_INTEREST:
        p->peer_interested = 0;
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
    case MSG_EXTENDED:
        if (plen >= 1) {
            if (payload[0] == EXT_HANDSHAKE_ID)
                parse_ext_handshake(p, payload + 1, plen - 1);
            else if (payload[0] == EXT_PEX_ID && !p->private_torrent)
                parse_pex(p, ctx, payload + 1, plen - 1);
        }
        break;
    case MSG_PORT:
        /* BEP 5: its DHT node. Kept for torrent.c, which pings it; only
           the first, so a peer cannot make us ping again and again. */
        if (ctx->dht_port && plen == 2 && !p->dht_port_seen) {
            p->dht_port_seen = 1;
            p->dht_port = (uint16_t)((payload[0] << 8) | payload[1]);
        }
        break;
    default:
        /* Unknown messages: ignored. */
        break;
    }

    p->last_recv_ms = now_ms();
    p->rbuf_head += 4 + msg_len;
    return 1;
}

/* Bytes after the MSE handshake are already encrypted traffic. */
static void mse_finished(peer_t *p) {
    p->mse_active = 1;
    uint32_t rem = p->rbuf_len - p->rbuf_head;
    if (rem)
        rc4_crypt(&p->mse.recv_rc4, p->rbuf + p->rbuf_head,
                  p->rbuf + p->rbuf_head, rem);
    p->state = PS_HANDSHAKE;
}

int peer_process(peer_t *p, const peer_ctx_t *ctx,
                 peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud) {
    /* An accepted peer opens with a BT handshake in the clear or with MSE's
       pubA, 96 random bytes that do not start like one. */
    if (p->state == PS_HANDSHAKE && p->incoming && !p->handshake_sent &&
        !p->mse_active) {
        uint32_t have = p->rbuf_len - p->rbuf_head;
        const uint8_t *in = p->rbuf + p->rbuf_head;
        int plain = have >= 1 && in[0] == 19 &&
                    memcmp(in + 1, "BitTorrent protocol",
                           have - 1 < 19 ? have - 1 : 19) == 0;
        if (!plain && have > 0) {
            uint8_t priv[MSE_DH_LEN];
            mse_dh_private(priv);
            mse_server_start(&p->mse, ctx->info_hash, priv);
            p->state = PS_MSE;
        }
    }

    if (p->state == PS_MSE) {
        uint8_t out[256];
        size_t consumed = 0, produced = 0;
        const int step = p->mse.state;
        mse_status_t s = p->incoming
            ? mse_server_feed(&p->mse, p->rbuf + p->rbuf_head,
                              p->rbuf_len - p->rbuf_head, &consumed, out,
                              sizeof(out), &produced)
            : mse_client_feed(&p->mse, p->rbuf + p->rbuf_head,
                              p->rbuf_len - p->rbuf_head, &consumed, out,
                              sizeof(out), &produced);
        p->rbuf_head += (uint32_t)consumed;
        if (produced && !peer_send_raw(p, out, (uint32_t)produced))
            return -1;
        if (s == MSE_FAIL) {
            p->fail = PEER_FAIL_MSE;
            p->fail_step = step;
            return -1;
        }
        if (s == MSE_DONE)
            mse_finished(p);
    }

    if (p->state == PS_HANDSHAKE) {
        int r = process_handshake(p, ctx);
        if (r < 0) return -1;
        if (r > 0) {
            if (!p->handshake_sent && !peer_send_handshake(p, ctx))
                return -1;
            peer_send_bitfield(p, ctx->our_bf, ctx->bf_bytes);
            if (p->supports_ext)
                peer_send_ext_handshake(p, ctx->listen_port);
            if (ctx->dht_port && p->supports_dht) {
                uint8_t port_msg[3] = {MSG_PORT, (uint8_t)(ctx->dht_port >> 8),
                                       (uint8_t)ctx->dht_port};
                send_msg(p, port_msg, sizeof(port_msg));
            }
            peer_set_interested(p, !p->upload_only);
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
    if (p->mse_active)
        rc4_crypt(&p->mse.recv_rc4, p->rbuf + p->rbuf_len,
                  p->rbuf + p->rbuf_len, len);
    p->rbuf_len += len;
    return 0;
}

int peer_recv(peer_t *p, const peer_ctx_t *ctx,
              peer_on_block_fn on_block, peer_on_have_fn on_have, void *ud) {
    /* Check connect completion */
    if (p->state == PS_CONNECTING) {
        int err = net_socket_error(p->fd);
        if (err) {
            p->fail = PEER_FAIL_CONNECT;
            p->fail_err = err;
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
        if (n < 0) {
            if (net_would_block()) return 0;
            if (!p->fail) {
                p->fail = PEER_FAIL_RECV;
                p->fail_err = net_last_error();
            }
            return -1;
        }
        if (n == 0) { /* EOF */
            if (!p->fail) p->fail = PEER_FAIL_EOF;
            return -1;
        }
        /* Decrypt once, in place, before any parsing. Not during PS_MSE: the
           handshake does its own crypto. */
        if (p->mse_active)
            rc4_crypt(&p->mse.recv_rc4, p->rbuf + p->rbuf_len,
                      p->rbuf + p->rbuf_len, (uint32_t)n);
        p->rbuf_len += (uint32_t)n;
    }
}
