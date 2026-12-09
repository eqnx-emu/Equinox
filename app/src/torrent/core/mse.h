/*
 * Message Stream Encryption / Protocol Encryption (MSE/PE), ported from
 * PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae, GPL-3.0).
 * Equinox uses mbedtls for the modular exponentiation on every target and
 * adds the receiving side (mse_server_*), for peers that dial us.
 *
 * Pure and buffer-driven: no sockets. The peer layer feeds the bytes it
 * received and sends the bytes produced.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MSE_DH_LEN   96   /* 768-bit DH public key / shared secret, big-endian */
#define MSE_VC_LEN   8    /* verification constant: 8 zero bytes */

/* crypto_provide / crypto_select bitfield. */
#define MSE_CRYPTO_PLAINTEXT 0x01u
#define MSE_CRYPTO_RC4       0x02u

typedef struct {
    uint8_t s[256];
    uint8_t i, j;
} rc4_t;

void rc4_init(rc4_t *rc4, const uint8_t *key, size_t key_len);
/* XOR `len` keystream bytes over in->out (in==out allowed). */
void rc4_crypt(rc4_t *rc4, const uint8_t *in, uint8_t *out, size_t len);
void rc4_discard(rc4_t *rc4, size_t n);

/* Diffie-Hellman, g = 2 and the MSE 768-bit prime, big-endian. */
extern const uint8_t MSE_PRIME[MSE_DH_LEN];

/* A fresh 160-bit private exponent, zero-padded to MSE_DH_LEN. */
void mse_dh_private(uint8_t priv[MSE_DH_LEN]);
/* pub = 2^priv mod P. */
void mse_dh_public(const uint8_t priv[MSE_DH_LEN], uint8_t pub[MSE_DH_LEN]);
/* secret = peer_pub^priv mod P. */
void mse_dh_secret(const uint8_t priv[MSE_DH_LEN],
                   const uint8_t peer_pub[MSE_DH_LEN],
                   uint8_t secret[MSE_DH_LEN]);

/* RC4 keyed by SHA1(label | S | SKEY) with its first 1024 bytes dropped.
   "keyA" encrypts what the dialing side sends, "keyB" what it receives. */
void mse_stream_key(const char label[4], const uint8_t secret[MSE_DH_LEN],
                    const uint8_t info_hash[20], rc4_t *out);

#define MSE_MAX_PAD  512   /* PadA..PadD are 0..512 bytes */
#define MSE_MAX_IA   68    /* we piggyback exactly the 68-byte BT handshake */

typedef enum {
    MSE_CONTINUE = 0, /* call feed() again with more input */
    MSE_DONE     = 1, /* send_rc4/recv_rc4 are live; the rest is encrypted */
    MSE_FAIL     = -1 /* the peer is not MSE/RC4 capable or framing was invalid */
} mse_status_t;

typedef struct {
    int state;
    uint8_t priv[MSE_DH_LEN];
    uint8_t info_hash[20];
    uint8_t ia[MSE_MAX_IA];
    size_t  ia_len;

    rc4_t send_rc4;
    rc4_t recv_rc4;
    uint8_t vc_expect[MSE_VC_LEN]; /* dialing side: the peer's encrypted VC */
    uint8_t req1[20];              /* receiving side: HASH('req1', S) */
    uint8_t req23[20];             /* receiving side: req2 xor req3 */

    uint32_t skipped;              /* bytes skipped while resynchronising */
    uint8_t  select_buf[20 + 14];  /* the fixed-size fields being read */
    uint32_t select_have;
    uint32_t padd_remaining;
} mse_client_t;

/*
 * Dialing side. start() writes pubA (no padA) to `out` and keeps `ia` (the BT
 * handshake) to send inside the encrypted request. feed() consumes received
 * bytes (*consumed), writes bytes to send (*produced), and returns MSE_DONE
 * once the peer's crypto_select and padD are read. Bytes left unconsumed
 * must be presented again on the next call.
 */
mse_status_t mse_client_start(mse_client_t *c, const uint8_t info_hash[20],
                              const uint8_t priv[MSE_DH_LEN],
                              const uint8_t *pad, size_t pad_len,
                              const uint8_t *ia, size_t ia_len,
                              uint8_t *out, size_t out_cap, size_t *produced);
mse_status_t mse_client_feed(mse_client_t *c, const uint8_t *in, size_t in_len,
                             size_t *consumed, uint8_t *out, size_t out_cap,
                             size_t *produced);

/*
 * Receiving side, for a torrent whose hash is `info_hash`. feed() reads pubA,
 * answers pubB, finds the request, checks it names our torrent, selects RC4
 * and returns MSE_DONE right after len(IA): the bytes that follow (IA, the
 * peer's BT handshake) are the start of the encrypted stream.
 */
void mse_server_start(mse_client_t *c, const uint8_t info_hash[20],
                      const uint8_t priv[MSE_DH_LEN]);
mse_status_t mse_server_feed(mse_client_t *c, const uint8_t *in, size_t in_len,
                             size_t *consumed, uint8_t *out, size_t out_cap,
                             size_t *produced);

/* The step a handshake is at (or failed at, given the state before the
   feed that failed), for the log. */
const char *mse_step_name(int state);

#ifdef __cplusplus
}
#endif
