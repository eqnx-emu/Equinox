/*
 * Ported from PiPEnx (https://github.com/i3sey/pipensx, commit 5f1bcae,
 * GPL-3.0). Equinox kept the whole-torrent announce only: the per-URL entry
 * points (magnet resolving) and their status struct were removed. The scrape
 * at the end is Equinox's own, on the same HTTP and UDP code.
 */
#include "client_identity.h"
#include "tracker.h"
#include "bencode.h"
#include "util.h"
#include "net.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include <time.h>

/* ---- helpers ---- */
static void url_encode_hash(char *out, size_t outsz, const uint8_t *hash, size_t len) {
    size_t off = 0;
    for (size_t i = 0; i < len && off + 4 < outsz; i++) {
        if ((hash[i] >= '0' && hash[i] <= '9') ||
            (hash[i] >= 'A' && hash[i] <= 'Z') ||
            (hash[i] >= 'a' && hash[i] <= 'z') ||
            hash[i] == '-' || hash[i] == '_' || hash[i] == '.' || hash[i] == '~') {
            out[off++] = (char)hash[i];
        } else {
            off += snprintf(out+off, outsz-off, "%%%02X", hash[i]);
        }
    }
    out[off] = 0;
}

/* ---- HTTP tracker via libcurl ---- */
#include <curl/curl.h>

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} curl_buf_t;

typedef struct {
    tracker_cancel_cb callback;
    void *user;
} tracker_cancel_t;

static int tracker_cancelled(const tracker_cancel_t *cancel) {
    return cancel && cancel->callback && cancel->callback(cancel->user);
}

static int curl_progress_cb(void *user, curl_off_t download_total,
                            curl_off_t download_now, curl_off_t upload_total,
                            curl_off_t upload_now) {
    (void)download_total;
    (void)download_now;
    (void)upload_total;
    (void)upload_now;
    return tracker_cancelled((const tracker_cancel_t *)user);
}

static const char *tracker_event_query(int event) {
    switch (event) {
    case TRACKER_EVENT_COMPLETED: return "&event=completed";
    case TRACKER_EVENT_STARTED:   return "&event=started";
    case TRACKER_EVENT_STOPPED:   return "&event=stopped";
    case TRACKER_EVENT_PAUSED:    return "&event=paused";
    default: return "";
    }
}

static int http_build_announce_url(char *out, size_t outsz, const char *url,
                                   const uint8_t *info_hash,
                                   const uint8_t *peer_id,
                                   uint16_t listen_port,
                                   int64_t downloaded, int64_t left, int64_t uploaded,
                                   int event) {
    char ih_enc[64], pid_enc[64];
    url_encode_hash(ih_enc, sizeof(ih_enc), info_hash, 20);
    url_encode_hash(pid_enc, sizeof(pid_enc), peer_id, 20);

    int n = snprintf(out, outsz,
                     "%s%cinfo_hash=%s&peer_id=%s&port=%u"
                     "&uploaded=%lld&downloaded=%lld&left=%lld"
                     "&compact=1%s&numwant=200",
                     url, strchr(url, '?') ? '&' : '?', ih_enc, pid_enc,
                     (unsigned)listen_port,
                     (long long)uploaded, (long long)downloaded, (long long)left,
                     tracker_event_query(event));
    return n >= 0 && (size_t)n < outsz;
}

#define TRACKER_RESPONSE_MAX (1024 * 1024)

static size_t curl_write_cb(void *ptr, size_t sz, size_t nmemb, void *ud) {
    curl_buf_t *b = (curl_buf_t*)ud;
    size_t total = sz * nmemb;
    /* Equinox: the tracker URL comes from the .torrent, so its answer is
       untrusted. 200 compact peers are 1.2 KiB. */
    if (b->len + total > TRACKER_RESPONSE_MAX) return 0;
    uint8_t *newbuf = (uint8_t*)realloc(b->data, b->len + total + 1);
    if (!newbuf) return 0;
    b->data = newbuf;
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    return total;
}

/* The host of a tracker URL, for the log: no path, no passkey. */
static void url_host(const char *url, char *out, size_t cap) {
    const char *s = strstr(url, "://");
    s = s ? s + 3 : url;
    size_t n = strcspn(s, "/?#");
    const char *at = memchr(s, '@', n);
    if (at) {
        n -= (size_t)(at + 1 - s);
        s = at + 1;
    }
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

/* The body of a GET into buf, 1 on a 2xx answer; buf->data is the caller's to
   free either way. `log_url` names the tracker in the log. */
static int http_get(const char *full_url, const char *log_url, long timeout_ms,
                    const tracker_cancel_t *cancel, curl_buf_t *buf) {
    CURL *curl = curl_easy_init();
    if (!curl) return 0;

    curl_easy_setopt(curl, CURLOPT_URL, full_url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, TORRENT_USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
    /* Every handle here runs on a background thread; without this
       libcurl installs signal handlers to time out DNS, which is not
       thread-safe (libcurl-thread(3)). */
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    long tls12_only = (long)CURL_SSLVERSION_TLSv1_2 |
                      (long)CURL_SSLVERSION_MAX_TLSv1_2;
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, tls12_only);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    if (cancel && cancel->callback) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void *)cancel);
    }
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK || status < 200 || status >= 300) {
        if (rc == CURLE_ABORTED_BY_CALLBACK && tracker_cancelled(cancel))
            log_msg("[tracker] HTTP %s: cancelled\n", log_url);
        else if (rc != CURLE_OK)
            log_msg("[tracker] HTTP %s: %s\n", log_url, curl_easy_strerror(rc));
        else
            log_msg("[tracker] HTTP %s: status %ld\n", log_url, status);
        return 0;
    }
    return buf->data != NULL;
}

/* The most any tracker said of the swarm. */
static void swarm_put(tracker_scrape_t *swarm, int64_t seeders, int64_t leechers) {
    if (seeders < 0 || leechers < 0) return;
    const int32_t s = seeders > INT32_MAX ? INT32_MAX : (int32_t)seeders;
    const int32_t l = leechers > INT32_MAX ? INT32_MAX : (int32_t)leechers;
    if (!swarm->found || s > swarm->seeders) swarm->seeders = s;
    if (!swarm->found || l > swarm->leechers) swarm->leechers = l;
    swarm->found = 1;
}

/* The longest re-announce interval any tracker asked for: every tracker is
   announced to at once, so none is asked more often than it wants. */
static void swarm_interval(tracker_scrape_t *swarm, int64_t seconds) {
    if (!swarm || seconds <= 0) return;
    const int32_t s = seconds > INT32_MAX ? INT32_MAX : (int32_t)seconds;
    if (s > swarm->interval) swarm->interval = s;
}

static uint32_t http_announce(const char *url,
                                   const uint8_t *info_hash,
                                   const uint8_t *peer_id,
                                   uint16_t listen_port,
                                   int64_t downloaded, int64_t left, int64_t uploaded,
                                   uint8_t *compact_out, uint32_t max_peers,
                                   int event,
                                   const tracker_cancel_t *cancel,
                                   tracker_scrape_t *swarm) {
    if (tracker_cancelled(cancel))
        return 0;
    char full_url[1024];
    if (!http_build_announce_url(full_url, sizeof(full_url), url, info_hash,
                                 peer_id, listen_port, downloaded, left, uploaded,
                                 event))
        return 0;

    curl_buf_t buf = {0};
    char host[128];
    url_host(url, host, sizeof(host));
    /* Stopped runs from destroy; keep it short so a dead tracker cannot
       stall pause. Started/none keep the usual 5s. */
    if (!http_get(full_url, host, event == TRACKER_EVENT_STOPPED ? 1000L : 5000L,
                  cancel, &buf)) {
        free(buf.data);
        return 0;
    }

    /* Parse bencode response */
    const char *p = (const char*)buf.data;
    const char *end = p + buf.len;
    be_node_t root;
    if (!be_decode(&p, end, &root) || root.type != BE_DICT) {
        free(buf.data);
        return 0;
    }

    /* Check for failure */
    be_node_t fail;
    if (be_dict_get(root.buf, root.buf+root.raw_len, "failure reason", 14, &fail)
        && fail.type == BE_STR) {
        char tmp[128];
        size_t n = fail.slen < 127 ? fail.slen : 127;
        memcpy(tmp, fail.sval, n); tmp[n] = 0;
        log_msg("[tracker] HTTP %s: failure: %s\n", host, tmp);
        free(buf.data);
        return 0;
    }

    /* What it says of the swarm (BEP 3 "complete"/"incomplete"), when it says it. */
    be_node_t complete, incomplete;
    if (swarm) swarm->answered = 1;
    if (swarm &&
        be_dict_get(root.buf, root.buf+root.raw_len, "complete", 8, &complete) && complete.type == BE_INT &&
        be_dict_get(root.buf, root.buf+root.raw_len, "incomplete", 10, &incomplete) && incomplete.type == BE_INT)
        swarm_put(swarm, complete.ival, incomplete.ival);

    /* Extract compact peers */
    be_node_t peers;
    uint32_t count = 0;
    if (be_dict_get(root.buf, root.buf+root.raw_len, "peers", 5, &peers) && peers.type == BE_STR) {
        count = (uint32_t)(peers.slen / 6);
        if (count > max_peers) count = max_peers;
        memcpy(compact_out, peers.sval, count * 6);
    }
    be_node_t interval;
    long long every = -1;
    if (be_dict_get(root.buf, root.buf+root.raw_len, "interval", 8, &interval) &&
        interval.type == BE_INT)
        every = (long long)interval.ival;
    swarm_interval(swarm, every);
    log_msg("[tracker] HTTP %s: %u peers, interval %lld s\n", host, count, every);

    free(buf.data);
    return count;
}

/* ---- UDP tracker (BEP15) ---- */
#define UDP_MAGIC  0x41727101980ULL
#define UDP_CONNECT  0
#define UDP_ANNOUNCE 1
#define UDP_SCRAPE   2
#ifndef UDP_RETRIES
#define UDP_RETRIES 3
#endif
#ifndef UDP_RETRY_TIMEOUT_MS
#define UDP_RETRY_TIMEOUT_MS 2500
#endif

static void wr64be(uint8_t *p, uint64_t v) {
    p[0]=(v>>56)&0xFF; p[1]=(v>>48)&0xFF;
    p[2]=(v>>40)&0xFF; p[3]=(v>>32)&0xFF;
    p[4]=(v>>24)&0xFF; p[5]=(v>>16)&0xFF;
    p[6]=(v>> 8)&0xFF; p[7]=(v    )&0xFF;
}

static void wr32be(uint8_t *p, uint32_t v) {
    p[0]=(v>>24)&0xFF; p[1]=(v>>16)&0xFF;
    p[2]=(v>> 8)&0xFF; p[3]=(v    )&0xFF;
}

static void udp_build_announce_packet(uint8_t ann[98], uint64_t conn_id,
                                      uint32_t txid,
                                      const uint8_t *info_hash,
                                      const uint8_t *peer_id,
                                      uint16_t listen_port,
                                      int64_t downloaded, int64_t left, int64_t uploaded,
                                      int event) {
    memset(ann, 0, 98);
    wr64be(ann, conn_id);
    wr32be(ann + 8, UDP_ANNOUNCE);
    wr32be(ann + 12, txid);
    memcpy(ann + 16, info_hash, 20);
    memcpy(ann + 36, peer_id, 20);
    wr64be(ann + 56, downloaded < 0 ? 0 : (uint64_t)downloaded);
    wr64be(ann + 64, left < 0 ? 0 : (uint64_t)left);
    wr64be(ann + 72, uploaded < 0 ? 0 : (uint64_t)uploaded);
    wr32be(ann + 80, event == TRACKER_EVENT_PAUSED ? 0 : (uint32_t)event);
    /* num_want: -1 lets the tracker choose its default. */
    ann[92]=0xFF; ann[93]=0xFF; ann[94]=0xFF; ann[95]=0xFF;
    ann[96]=(listen_port>>8)&0xFF; ann[97]=listen_port&0xFF;
}

static uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|(uint32_t)p[3];
}

static void udp_build_connect_packet(uint8_t req[16], uint32_t txid) {
    wr64be(req, UDP_MAGIC);
    wr32be(req + 8, UDP_CONNECT);
    wr32be(req + 12, txid);
}

static int udp_poll_read(socket_t fd, int timeout_ms,
                         const tracker_cancel_t *cancel) {
    int waited = 0;
    while (waited < timeout_ms) {
        if (tracker_cancelled(cancel))
            return -1;
        int slice = timeout_ms - waited;
        if (slice > 100)
            slice = 100;
        struct pollfd pfd;
        memset(&pfd, 0, sizeof(pfd));
        pfd.fd = fd;
        pfd.events = POLLIN;
        int rc = poll(&pfd, 1, slice);
        if (rc != 0)
            return rc;
        waited += slice;
    }
    return 0;
}

/* BEP-15: every reply repeats the action and transaction_id of the request.
   Checking both, plus the source address, is what keeps an unsolicited
   datagram on our ephemeral port from steering the exchange. */
static int udp_reply_matches(const uint8_t *resp, uint32_t action,
                             uint32_t txid,
                             const struct sockaddr_in *expect,
                             const struct sockaddr_in *from) {
    if (from->sin_addr.s_addr != expect->sin_addr.s_addr ||
        from->sin_port != expect->sin_port)
        return 0;
    return rd32be(resp) == action && rd32be(resp + 4) == txid;
}

static uint32_t udp_announce(const char *host, uint16_t tport,
                             const uint8_t *info_hash,
                             const uint8_t *peer_id,
                             uint16_t listen_port,
                             int64_t downloaded, int64_t left, int64_t uploaded,
                             uint8_t *compact_out, uint32_t max_peers,
                             int event,
                             const tracker_cancel_t *cancel,
                             tracker_scrape_t *swarm) {
    if (tracker_cancelled(cancel))
        return 0;
    struct sockaddr_in addr;
    if (!net_resolve(host, tport, &addr)) return 0;

    socket_t fd = net_udp_socket(0);
    if (fd == INVALID_SOCK) return 0;

    /* Connect phase. The transaction_id: BEP-15 uses it to match responses
       to requests, so a predictable one (it was the clock) is a spoofing aid. */
    uint8_t con_req[16];
    uint32_t txid = 0;
    rand_bytes((uint8_t*)&txid, sizeof(txid));
    udp_build_connect_packet(con_req, txid);

    uint8_t con_resp[16];
    struct sockaddr_in from;
    socklen_t alen = sizeof(from);

    int connected = 0;
    for (int attempt = 1; attempt <= UDP_RETRIES; ++attempt) {
        if (tracker_cancelled(cancel)) {
            log_msg("[tracker] UDP %s:%u: cancelled during connect\n",
                    host, tport);
            net_close(fd); return 0;
        }
        sendto(fd, (const void*)con_req, 16, 0, (struct sockaddr*)&addr, sizeof(addr));
        int poll_rc = udp_poll_read(fd, UDP_RETRY_TIMEOUT_MS, cancel);
        if (poll_rc <= 0) {
            if (poll_rc < 0) {
                log_msg("[tracker] UDP %s:%u: cancelled during connect\n",
                        host, tport);
                net_close(fd); return 0;
            }
            log_msg("[tracker] UDP %s:%u: connect timeout (%d/%d)\n",
                    host, tport, attempt, UDP_RETRIES);
            continue;
        }

        /* Read into a scratch address: passing &addr here let whoever answered
           first replace the tracker we resolved, and the announce below then
           went to them. */
        alen = sizeof(from);
        if (recvfrom(fd, (void*)con_resp, 16, 0, (struct sockaddr*)&from, &alen) < 16) {
            log_msg("[tracker] UDP %s:%u: short connect reply (%d/%d)\n",
                    host, tport, attempt, UDP_RETRIES);
            continue;
        }
        if (!udp_reply_matches(con_resp, UDP_CONNECT, txid, &addr, &from)) {
            log_msg("[tracker] UDP %s:%u: bogus connect reply\n", host, tport);
            net_close(fd); return 0;
        }
        connected = 1;
        break;
    }
    if (!connected) {
        net_close(fd); return 0;
    }
    uint64_t conn_id =((uint64_t)con_resp[8]<<56)|((uint64_t)con_resp[9]<<48)|
                       ((uint64_t)con_resp[10]<<40)|((uint64_t)con_resp[11]<<32)|
                       ((uint64_t)con_resp[12]<<24)|((uint64_t)con_resp[13]<<16)|
                       ((uint64_t)con_resp[14]<< 8)|((uint64_t)con_resp[15]);

    /* Announce phase */
    uint8_t ann[98];
    txid++;
    udp_build_announce_packet(ann, conn_id, txid, info_hash, peer_id,
                              listen_port, downloaded, left, uploaded, event);

    uint8_t resp[1500];
    ssize_t rlen = 0;
    int announced = 0;
    for (int attempt = 1; attempt <= UDP_RETRIES; ++attempt) {
        if (tracker_cancelled(cancel)) {
            log_msg("[tracker] UDP %s:%u: cancelled during announce\n",
                    host, tport);
            net_close(fd); return 0;
        }
        sendto(fd, (const void*)ann, 98, 0, (struct sockaddr*)&addr, sizeof(addr));
        int poll_rc = udp_poll_read(fd, UDP_RETRY_TIMEOUT_MS, cancel);
        if (poll_rc <= 0) {
            if (poll_rc < 0) {
                log_msg("[tracker] UDP %s:%u: cancelled during announce\n",
                        host, tport);
                net_close(fd); return 0;
            }
            log_msg("[tracker] UDP %s:%u: announce timeout (%d/%d)\n",
                    host, tport, attempt, UDP_RETRIES);
            continue;
        }

        alen = sizeof(from);
        rlen = recvfrom(fd, (void*)resp, sizeof(resp), 0,
                        (struct sockaddr*)&from, &alen);
        if (rlen < 20) {
            log_msg("[tracker] UDP %s:%u: short announce reply (%d/%d)\n",
                    host, tport, attempt, UDP_RETRIES);
            continue;
        }
        if (!udp_reply_matches(resp, UDP_ANNOUNCE, txid, &addr, &from)) {
            log_msg("[tracker] UDP %s:%u: bogus announce reply\n", host, tport);
            net_close(fd); return 0;
        }
        announced = 1;
        break;
    }
    net_close(fd);

    if (!announced)
        return 0;
    /* action, transaction, interval, leechers, seeders (BEP 15) */
    if (swarm) {
        swarm->answered = 1;
        swarm_put(swarm, rd32be(resp + 16), rd32be(resp + 12));
    }
    swarm_interval(swarm, rd32be(resp + 8));
    uint32_t count = (uint32_t)((rlen - 20) / 6);
    if (count > max_peers) count = max_peers;
    memcpy(compact_out, resp + 20, count * 6);
    log_msg("[tracker] UDP %s:%u: %u peers, interval %u s\n", host, tport, count,
            (unsigned)rd32be(resp + 8));
    return count;
}

/* ---- public API ---- */
/* Equinox test hook: stands in for a resolver that does not return. */
static atomic_uint g_debug_stall_ms;

void tracker_debug_stall_ms(uint32_t ms) { atomic_store(&g_debug_stall_ms, ms); }

static uint32_t announce_url(const char *url, const uint8_t *info_hash,
                             const uint8_t *peer_id, uint16_t listen_port,
                             int64_t downloaded, int64_t left, int64_t uploaded,
                             uint8_t *compact_out, uint32_t max_peers,
                             int event, const tracker_cancel_t *cancel,
                             tracker_scrape_t *swarm) {
    if (strncmp(url, "http", 4) == 0)
        return http_announce(url, info_hash, peer_id, listen_port, downloaded,
                             left, uploaded, compact_out, max_peers, event,
                             cancel, swarm);
    if (strncmp(url, "udp://", 6) == 0) {
        char host[128] = "";
        unsigned port = 80;
        if (sscanf(url + 6, "%127[^:/]:%u", host, &port) < 1 || port > 65535)
            return 0;
        return udp_announce(host, (uint16_t)port, info_hash, peer_id,
                            listen_port, downloaded, left, uploaded,
                            compact_out, max_peers, event, cancel, swarm);
    }
    return 0;
}

uint32_t tracker_announce_stats(const metainfo_t *mi,
                          const uint8_t *peer_id,
                          uint16_t listen_port,
                          int64_t downloaded, int64_t left, int64_t uploaded,
                          uint8_t *compact_out, uint32_t max_peers,
                          int event,
                          tracker_cancel_cb cancel, void *cancel_user,
                          tracker_scrape_t *swarm) {
    uint32_t total = 0;
    uint8_t tmp[200*6];
    tracker_cancel_t cancel_ctx = { cancel, cancel_user };

    for (uint32_t left = atomic_load(&g_debug_stall_ms); left > 0;) {
        uint32_t nap_ms = left < 50 ? left : 50;
        struct timespec nap = {0, (long)nap_ms * 1000 * 1000};
        nanosleep(&nap, NULL);
        left -= nap_ms;
    }

    for (uint32_t t = 0; t < mi->num_trackers && total < max_peers; t++) {
        /* Each tracker blocks for up to CURLOPT_TIMEOUT, and there can be
           MAX_TRACKERS of them — a teardown waiting on this thread must not
           have to sit through the whole list. */
        if (cancel && cancel(cancel_user)) {
            log_msg("[tracker] announce cancelled after %u tracker(s)\n", t);
            break;
        }
        const char *url = mi->trackers[t];
        uint32_t n = 0;

        n = announce_url(url, mi->info_hash, peer_id, listen_port, downloaded,
                         left, uploaded, tmp, 200, event, &cancel_ctx, swarm);

        uint32_t can = (total + n <= max_peers) ? n : max_peers - total;
        memcpy(compact_out + total*6, tmp, can*6);
        total += can;
    }
    return total;
}

/* ---- scrape: seeds, peers and downloads of many torrents at once ----
 * Equinox's own (BEP 48 over HTTP, BEP 15 action 2 over UDP). */

/* A UDP request sent again every this much while the time lasts. */
#define UDP_SCRAPE_RESEND_MS 1500

static void scrape_put(tracker_scrape_t *one, uint64_t seeders, uint64_t leechers,
                       uint64_t downloads) {
    one->seeders = seeders > INT32_MAX ? INT32_MAX : (int32_t)seeders;
    one->leechers = leechers > INT32_MAX ? INT32_MAX : (int32_t)leechers;
    one->downloads = downloads > INT32_MAX ? INT32_MAX : (int32_t)downloads;
    one->found = 1;
}

int tracker_scrape_url(const char *announce, char *out, size_t outsz) {
    size_t scheme;
    if (strncmp(announce, "http://", 7) == 0) scheme = 7;
    else if (strncmp(announce, "https://", 8) == 0) scheme = 8;
    else return 0;
    const char *query = strchr(announce, '?');
    const char *path_end = query ? query : announce + strlen(announce);
    const char *slash = NULL;
    for (const char *p = announce + scheme; p < path_end; p++)
        if (*p == '/') slash = p;
    if (!slash || (size_t)(path_end - slash - 1) < 8 || strncmp(slash + 1, "announce", 8) != 0)
        return 0;
    int n = snprintf(out, outsz, "%.*sscrape%s", (int)(slash + 1 - announce), announce, slash + 9);
    return n > 0 && (size_t)n < outsz;
}

int tracker_parse_http_scrape(const char *body, size_t len, const uint8_t (*hashes)[20],
                              size_t count, tracker_scrape_t *out) {
    memset(out, 0, count * sizeof(*out));
    const char *p = body;
    be_node_t root, files;
    if (!be_decode(&p, body + len, &root) || root.type != BE_DICT) return 0;
    const char *root_end = root.buf + root.raw_len;
    if (!be_dict_get(root.buf, root_end, "files", 5, &files) || files.type != BE_DICT) return 0;
    const char *files_end = files.buf + files.raw_len;
    for (size_t i = 0; i < count; i++) {
        be_node_t one, v;
        if (!be_dict_get(files.buf, files_end, (const char *)hashes[i], 20, &one) || one.type != BE_DICT)
            continue;
        const char *one_end = one.buf + one.raw_len;
        uint64_t got[3] = {0, 0, 0};
        static const char *const keys[3] = {"complete", "incomplete", "downloaded"};
        for (int k = 0; k < 3; k++)
            if (be_dict_get(one.buf, one_end, keys[k], strlen(keys[k]), &v) && v.type == BE_INT && v.ival > 0)
                got[k] = (uint64_t)v.ival;
        scrape_put(&out[i], got[0], got[1], got[2]);
    }
    return 1;
}

int tracker_parse_udp_scrape(const uint8_t *resp, size_t len, uint32_t txid, size_t count,
                             tracker_scrape_t *out) {
    memset(out, 0, count * sizeof(*out));
    if (len < 8 || rd32be(resp) != UDP_SCRAPE || rd32be(resp + 4) != txid) return 0;
    size_t n = (len - 8) / 12;
    if (n > count) n = count;
    /* seeders, completed, leechers: in the order asked */
    for (size_t i = 0; i < n; i++) {
        const uint8_t *one = resp + 8 + i * 12;
        scrape_put(&out[i], rd32be(one), rd32be(one + 8), rd32be(one + 4));
    }
    return 1;
}

static int http_scrape(const char *url, const uint8_t (*hashes)[20], size_t count,
                       tracker_scrape_t *out, int timeout_ms, const tracker_cancel_t *cancel) {
    char base[1024];
    if (!tracker_scrape_url(url, base, sizeof(base))) return 0;
    /* "&info_hash=" and up to 60 characters for each */
    size_t cap = strlen(base) + count * 72 + 1, off;
    char *full = (char *)malloc(cap);
    if (!full) return 0;
    off = (size_t)snprintf(full, cap, "%s", base);
    char sep = strchr(base, '?') ? '&' : '?';
    for (size_t i = 0; i < count; i++) {
        char enc[64];
        url_encode_hash(enc, sizeof(enc), hashes[i], 20);
        off += (size_t)snprintf(full + off, cap - off, "%cinfo_hash=%s", sep, enc);
        sep = '&';
    }
    curl_buf_t buf = {0};
    char host[128];
    url_host(url, host, sizeof(host));
    int ok = http_get(full, host, timeout_ms, cancel, &buf) &&
             tracker_parse_http_scrape((const char *)buf.data, buf.len, hashes, count, out);
    free(full);
    free(buf.data);
    return ok;
}

/* Sends req and waits for the tracker's reply to it (from addr, with
   `action` and `txid`), sending it again every UDP_SCRAPE_RESEND_MS, until
   deadline. Its length, or 0; 0 at once for an error reply (action 3). */
static size_t udp_ask(socket_t fd, const struct sockaddr_in *addr, const uint8_t *req,
                      size_t req_len, uint8_t *resp, size_t cap, uint32_t action,
                      uint32_t txid, uint64_t deadline, const tracker_cancel_t *cancel) {
    for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline || tracker_cancelled(cancel)) return 0;
        sendto(fd, (const void *)req, req_len, 0, (const struct sockaddr *)addr, sizeof(*addr));
        uint64_t until = now + UDP_SCRAPE_RESEND_MS < deadline ? now + UDP_SCRAPE_RESEND_MS : deadline;
        for (now = now_ms(); now < until; now = now_ms()) {
            int rc = udp_poll_read(fd, (int)(until - now), cancel);
            if (rc < 0) return 0;
            if (rc == 0) break;
            struct sockaddr_in from;
            socklen_t alen = sizeof(from);
            ssize_t n = recvfrom(fd, (void *)resp, cap, 0, (struct sockaddr *)&from, &alen);
            /* Another sender, or a late reply to a request before (a connect sent
               twice): still waiting. */
            if (n < 8 || from.sin_addr.s_addr != addr->sin_addr.s_addr ||
                from.sin_port != addr->sin_port || rd32be(resp + 4) != txid)
                continue;
            if (rd32be(resp) == action) return (size_t)n;
            if (rd32be(resp) == 3) return 0;
        }
    }
}

static int udp_scrape(const char *host, uint16_t port, const uint8_t (*hashes)[20], size_t count,
                      tracker_scrape_t *out, int timeout_ms, const tracker_cancel_t *cancel) {
    const uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    struct sockaddr_in addr;
    if (!net_resolve(host, port, &addr)) return 0;
    socket_t fd = net_udp_socket(0);
    if (fd == INVALID_SOCK) return 0;

    uint8_t req[16 + 20 * TRACKER_SCRAPE_MAX], resp[8 + 12 * TRACKER_SCRAPE_MAX];
    uint32_t txid = 0;
    rand_bytes((uint8_t *)&txid, sizeof(txid));
    udp_build_connect_packet(req, txid);
    size_t n = udp_ask(fd, &addr, req, 16, resp, sizeof(resp), UDP_CONNECT, txid, deadline, cancel);
    if (n < 16) {
        log_msg("[tracker] UDP scrape %s:%u: no connect\n", host, port);
        net_close(fd);
        return 0;
    }
    memcpy(req, resp + 8, 8); /* the connection id */
    wr32be(req + 8, UDP_SCRAPE);
    wr32be(req + 12, ++txid);
    for (size_t i = 0; i < count; i++) memcpy(req + 16 + 20 * i, hashes[i], 20);
    n = udp_ask(fd, &addr, req, 16 + 20 * count, resp, sizeof(resp), UDP_SCRAPE, txid, deadline, cancel);
    net_close(fd);
    int ok = n > 0 && tracker_parse_udp_scrape(resp, n, txid, count, out);
    if (!ok) log_msg("[tracker] UDP scrape %s:%u: no answer\n", host, port);
    return ok;
}

int tracker_scrape(const char *url, const uint8_t (*hashes)[20], size_t count,
                   tracker_scrape_t *out, int timeout_ms,
                   tracker_cancel_cb cancel, void *cancel_user) {
    memset(out, 0, count * sizeof(*out));
    if (count == 0 || count > TRACKER_SCRAPE_MAX) return 0;
    tracker_cancel_t cancel_ctx = { cancel, cancel_user };
    if (strncmp(url, "http", 4) == 0)
        return http_scrape(url, hashes, count, out, timeout_ms, &cancel_ctx);
    if (strncmp(url, "udp://", 6) == 0) {
        char host[128] = "";
        unsigned port = 80;
        if (sscanf(url + 6, "%127[^:/]:%u", host, &port) < 1 || port == 0 || port > 65535)
            return 0;
        return udp_scrape(host, (uint16_t)port, hashes, count, out, timeout_ms, &cancel_ctx);
    }
    return 0;
}
