#include "rtmp_pub.h"
#include "https_client.h"
#include "libressl_dyn.h"
#include "stream_log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* RTMP message types */
#define RTMP_MSG_SET_CHUNK_SIZE  1
#define RTMP_MSG_ABORT           2
#define RTMP_MSG_ACK             3
#define RTMP_MSG_USER_CTRL       4
#define RTMP_MSG_WIN_ACK_SIZE    5
#define RTMP_MSG_SET_PEER_BW     6
#define RTMP_MSG_AUDIO           8
#define RTMP_MSG_VIDEO           9
#define RTMP_MSG_AMF0_DATA      18
#define RTMP_MSG_AMF0_CMD       20

/* Chunk stream IDs */
#define CSID_PROTOCOL   2
#define CSID_COMMAND    3
#define CSID_AUDIO      4
#define CSID_VIDEO      6

/* Enhanced RTMP v2 Audio constants */
#define FLV_SOUND_FMT_EXHEADER   9u
#define EXAUDIO_PKT_SEQ_START    0u
#define EXAUDIO_PKT_CODED_FRAMES 1u

#define OUT_CHUNK_SIZE 4096u
#define MAX_RX_CSIDS   64

typedef struct rx_chunk_state {
    uint32_t ts;
    uint32_t ts_delta;
    uint32_t msg_len;
    uint8_t  msg_type;
    uint32_t msid;
    uint8_t *buf;
    size_t   cap;
    size_t   got;
} rx_chunk_state_t;

struct rtmp_pub {
    int fd;
    int is_tls;
    void *ssl_ctx;
    void *ssl;

    pthread_mutex_t tx_mtx;
    uint32_t out_chunk_size;
    uint32_t in_chunk_size;
    uint32_t stream_id;
    uint32_t tx_id;

    char host[256];
    char port[16];
    char app[256];
    char tc_url[512];
    char stream_key[256];

    /* Video state */
    uint8_t sps[128];
    size_t  sps_len;
    uint8_t pps[128];
    size_t  pps_len;
    int     avc_hdr_sent;
    int     seen_keyframe;
    uint8_t *v_scratch;
    size_t   v_scratch_cap;

    /* Audio state */
    uint32_t audio_codec;
    int      audio_hdr_sent;

    /* RX chunk reassembly */
    rx_chunk_state_t rx[MAX_RX_CSIDS];
    uint64_t bytes_sent;
    uint64_t bytes_recv;
    uint32_t win_ack_size;
    uint64_t last_ack_sent;
    int      published;
};

static void set_err(char *out, size_t cap, const char *fmt, ...) {
    if (!out || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, cap, fmt, ap);
    va_end(ap);
}

static inline void be16_put(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}
static inline void be24_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 16) & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)(v & 0xff);
}
static inline void be32_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xff);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}
static inline void le32_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}
static inline uint16_t be16_get(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t be24_get(const uint8_t *p) {
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}
static inline uint32_t be32_get(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t le32_get(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- Low-level socket / TLS I/O ---- */

static int io_write_all(rtmp_pub_t *p, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n;
        if (p->is_tls) {
            int chunk = (len - off > 16384u) ? 16384 : (int)(len - off);
            n = g_ssl.SSL_write(p->ssl, buf + off, chunk);
        } else {
            ssize_t r = send(p->fd, buf + off, len - off, 0);
            if (r < 0 && errno == EINTR) continue;
            n = (int)r;
        }
        if (n <= 0) return -1;
        off += (size_t)n;
        p->bytes_sent += (uint64_t)n;
    }
    return 0;
}

static int io_read_exact(rtmp_pub_t *p, uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n;
        if (p->is_tls) {
            int chunk = (len - off > 16384u) ? 16384 : (int)(len - off);
            n = g_ssl.SSL_read(p->ssl, buf + off, chunk);
        } else {
            ssize_t r = recv(p->fd, buf + off, len - off, 0);
            if (r < 0 && errno == EINTR) continue;
            n = (int)r;
        }
        if (n <= 0) return -1;
        off += (size_t)n;
        p->bytes_recv += (uint64_t)n;
    }
    return 0;
}

static int io_has_readable(rtmp_pub_t *p) {
    if (p->is_tls && g_ssl.SSL_pending && g_ssl.SSL_pending(p->ssl) > 0)
        return 1;
    struct pollfd pfd;
    pfd.fd = p->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int r = poll(&pfd, 1, 0);
    if (r < 0) return -1;
    if (r == 0) return 0;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    return (pfd.revents & POLLIN) ? 1 : 0;
}

/* ---- URL parser ---- */

static int parse_rtmp_url(const char *url, int *is_tls,
                          char *host, size_t host_cap,
                          char *port, size_t port_cap,
                          char *app, size_t app_cap,
                          char *tc_url, size_t tc_cap) {
    const char *rest = NULL;
    if (strncmp(url, "rtmps://", 8) == 0) {
        *is_tls = 1;
        rest = url + 8;
    } else if (strncmp(url, "rtmp://", 7) == 0) {
        *is_tls = 0;
        rest = url + 7;
    } else {
        return -1;
    }

    const char *slash = strchr(rest, '/');
    size_t hostport_len = slash ? (size_t)(slash - rest) : strlen(rest);
    if (hostport_len == 0 || hostport_len >= host_cap) return -1;

    const char *colon = memchr(rest, ':', hostport_len);
    if (colon) {
        size_t hlen = (size_t)(colon - rest);
        size_t plen = hostport_len - hlen - 1;
        if (hlen == 0 || hlen >= host_cap || plen == 0 || plen >= port_cap)
            return -1;
        memcpy(host, rest, hlen);
        host[hlen] = '\0';
        memcpy(port, colon + 1, plen);
        port[plen] = '\0';
    } else {
        memcpy(host, rest, hostport_len);
        host[hostport_len] = '\0';
        snprintf(port, port_cap, "%s", *is_tls ? "443" : "1935");
    }

    if (slash && slash[1] != '\0') {
        const char *a = slash + 1;
        size_t alen = strlen(a);
        while (alen > 0 && a[alen - 1] == '/') alen--;
        if (alen >= app_cap) return -1;
        memcpy(app, a, alen);
        app[alen] = '\0';
    } else {
        snprintf(app, app_cap, "live");
    }

    snprintf(tc_url, tc_cap, "%s://%s:%s/%s",
             *is_tls ? "rtmps" : "rtmp", host, port, app);
    return 0;
}

/* ---- AMF0 encoder ---- */

typedef struct amf_buf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    int      err;
} amf_buf_t;

static void amf_put_bytes(amf_buf_t *b, const void *src, size_t n) {
    if (b->err || b->len + n > b->cap) { b->err = 1; return; }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}
static void amf_put_u8(amf_buf_t *b, uint8_t v) { amf_put_bytes(b, &v, 1); }
static void amf_put_str_raw(amf_buf_t *b, const char *s) {
    size_t n = strlen(s);
    if (n > 0xffffu) { b->err = 1; return; }
    uint8_t hdr[2];
    be16_put(hdr, (uint16_t)n);
    amf_put_bytes(b, hdr, 2);
    amf_put_bytes(b, s, n);
}
static void amf_put_str(amf_buf_t *b, const char *s) {
    amf_put_u8(b, 0x02);
    amf_put_str_raw(b, s);
}
static void amf_put_num(amf_buf_t *b, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    uint8_t out[9];
    out[0] = 0x00;
    for (int i = 0; i < 8; i++) out[1 + i] = (uint8_t)((u >> (56 - i * 8)) & 0xff);
    amf_put_bytes(b, out, 9);
}
static void amf_put_bool(amf_buf_t *b, int v) {
    uint8_t out[2] = {0x01, v ? 1 : 0};
    amf_put_bytes(b, out, 2);
}
static void amf_put_null(amf_buf_t *b) { amf_put_u8(b, 0x05); }
static void amf_obj_begin(amf_buf_t *b) { amf_put_u8(b, 0x03); }
static void amf_obj_end(amf_buf_t *b) {
    static const uint8_t end[3] = {0x00, 0x00, 0x09};
    amf_put_bytes(b, end, 3);
}
static void amf_ecma_begin(amf_buf_t *b, uint32_t count) {
    uint8_t hdr[5];
    hdr[0] = 0x08;
    be32_put(hdr + 1, count);
    amf_put_bytes(b, hdr, 5);
}
static void amf_arr_begin(amf_buf_t *b, uint32_t count) {
    uint8_t hdr[5];
    hdr[0] = 0x0a;
    be32_put(hdr + 1, count);
    amf_put_bytes(b, hdr, 5);
}
static void amf_prop_str(amf_buf_t *b, const char *k, const char *v) {
    amf_put_str_raw(b, k);
    amf_put_str(b, v);
}
static void amf_prop_num(amf_buf_t *b, const char *k, double v) {
    amf_put_str_raw(b, k);
    amf_put_num(b, v);
}
static void amf_prop_bool(amf_buf_t *b, const char *k, int v) {
    amf_put_str_raw(b, k);
    amf_put_bool(b, v);
}

/* ---- Minimal AMF0 helpers for reading server command responses ---- */

static int amf_read_str(const uint8_t *buf, size_t len, size_t *pos,
                        char *out, size_t out_cap) {
    if (*pos + 3 > len || buf[*pos] != 0x02) return -1;
    uint16_t slen = be16_get(buf + *pos + 1);
    *pos += 3;
    if (*pos + slen > len) return -1;
    if (out && out_cap > 0) {
        size_t cp = (slen < out_cap - 1) ? slen : (out_cap - 1);
        memcpy(out, buf + *pos, cp);
        out[cp] = '\0';
    }
    *pos += slen;
    return 0;
}

static int amf_read_num(const uint8_t *buf, size_t len, size_t *pos, double *out) {
    if (*pos + 9 > len || buf[*pos] != 0x00) return -1;
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u = (u << 8) | buf[*pos + 1 + i];
    *pos += 9;
    if (out) memcpy(out, &u, 8);
    return 0;
}

static int mem_contains_str(const uint8_t *buf, size_t len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > len) return 0;
    for (size_t i = 0; i + nlen <= len; i++) {
        if (memcmp(buf + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

/* ---- RTMP Chunk TX (caller must hold tx_mtx) ---- */

static int rtmp_send_msg_locked(rtmp_pub_t *p, uint32_t csid,
                                uint8_t msg_type, uint32_t msid,
                                uint32_t ts_ms,
                                const uint8_t *payload, size_t len) {
    uint8_t hdr[16];
    size_t hlen = 0;
    int ext_ts = (ts_ms >= 0xffffffu);

    /* FMT 0 basic header (csid < 64) */
    hdr[hlen++] = (uint8_t)(csid & 0x3f);
    be24_put(hdr + hlen, ext_ts ? 0xffffffu : ts_ms); hlen += 3;
    be24_put(hdr + hlen, (uint32_t)len); hlen += 3;
    hdr[hlen++] = msg_type;
    le32_put(hdr + hlen, msid); hlen += 4;
    if (ext_ts) {
        be32_put(hdr + hlen, ts_ms);
        hlen += 4;
    }

    size_t off = 0;
    uint32_t csz = p->out_chunk_size ? p->out_chunk_size : 128u;
    size_t first = (len > csz) ? csz : len;

    if (io_write_all(p, hdr, hlen) < 0) return -1;
    if (first > 0 && io_write_all(p, payload, first) < 0) return -1;
    off += first;

    while (off < len) {
        uint8_t chdr[5];
        size_t chlen = 0;
        chdr[chlen++] = (uint8_t)(0xc0u | (csid & 0x3f)); /* FMT 3 */
        if (ext_ts) {
            be32_put(chdr + chlen, ts_ms);
            chlen += 4;
        }
        size_t part = (len - off > csz) ? csz : (len - off);
        if (io_write_all(p, chdr, chlen) < 0) return -1;
        if (io_write_all(p, payload + off, part) < 0) return -1;
        off += part;
    }
    return 0;
}

static int rtmp_send_set_chunk_size(rtmp_pub_t *p, uint32_t sz) {
    uint8_t b[4];
    be32_put(b, sz & 0x7fffffffu);
    int rc = rtmp_send_msg_locked(p, CSID_PROTOCOL, RTMP_MSG_SET_CHUNK_SIZE, 0, 0, b, 4);
    if (rc == 0) p->out_chunk_size = sz;
    return rc;
}

static int rtmp_send_ack_locked(rtmp_pub_t *p, uint32_t seq) {
    uint8_t b[4];
    be32_put(b, seq);
    return rtmp_send_msg_locked(p, CSID_PROTOCOL, RTMP_MSG_ACK, 0, 0, b, 4);
}

static int rtmp_send_pong_locked(rtmp_pub_t *p, uint32_t ts) {
    uint8_t b[6];
    be16_put(b, 7); /* EventType 7 = PingResponse */
    be32_put(b + 2, ts);
    return rtmp_send_msg_locked(p, CSID_PROTOCOL, RTMP_MSG_USER_CTRL, 0, 0, b, 6);
}

/* ---- RTMP Chunk RX ---- */

/* Reads chunks until one complete RTMP message is assembled.
 * If `return_on_ctrl` is non-zero, returns 1 after handling a protocol control
 * message (ACK, Ping, WindowAckSize, etc.) so poll_rx never blocks waiting for
 * another message on an idle socket.
 * Returns 0 on data/cmd message, 1 on handled ctrl message, <0 on error.
 */
static int rtmp_read_msg(rtmp_pub_t *p, int return_on_ctrl,
                         uint8_t *out_type, uint32_t *out_msid,
                         const uint8_t **out_buf, size_t *out_len) {
    for (;;) {
        uint8_t b0 = 0;
        if (io_read_exact(p, &b0, 1) < 0) return -1;
        uint8_t fmt = (b0 >> 6) & 3;
        uint32_t csid = b0 & 0x3f;
        if (csid == 0) {
            uint8_t b1 = 0;
            if (io_read_exact(p, &b1, 1) < 0) return -1;
            csid = 64u + b1;
        } else if (csid == 1) {
            uint8_t b12[2];
            if (io_read_exact(p, b12, 2) < 0) return -1;
            csid = 64u + b12[0] + 256u * b12[1];
        }
        if (csid >= MAX_RX_CSIDS) {
            slog("[rtmp] RX csid %u out of range\n", csid);
            return -1;
        }

        rx_chunk_state_t *st = &p->rx[csid];
        int need_ext_ts = 0;

        if (fmt == 0) {
            uint8_t mh[11];
            if (io_read_exact(p, mh, 11) < 0) return -1;
            st->ts = be24_get(mh);
            st->ts_delta = 0;
            st->msg_len = be24_get(mh + 3);
            st->msg_type = mh[6];
            st->msid = le32_get(mh + 7);
            need_ext_ts = (st->ts == 0xffffffu);
        } else if (fmt == 1) {
            uint8_t mh[7];
            if (io_read_exact(p, mh, 7) < 0) return -1;
            st->ts_delta = be24_get(mh);
            st->msg_len = be24_get(mh + 3);
            st->msg_type = mh[6];
            need_ext_ts = (st->ts_delta == 0xffffffu);
            if (!need_ext_ts) st->ts += st->ts_delta;
        } else if (fmt == 2) {
            uint8_t mh[3];
            if (io_read_exact(p, mh, 3) < 0) return -1;
            st->ts_delta = be24_get(mh);
            need_ext_ts = (st->ts_delta == 0xffffffu);
            if (!need_ext_ts) st->ts += st->ts_delta;
        } else {
            /* FMT 3: continuation */
            if (st->got == 0 && (st->ts >= 0xffffffu || st->ts_delta >= 0xffffffu))
                need_ext_ts = 1;
        }

        if (need_ext_ts) {
            uint8_t et[4];
            if (io_read_exact(p, et, 4) < 0) return -1;
            uint32_t v = be32_get(et);
            if (fmt == 0) st->ts = v;
            else st->ts += v;
        }

        if (st->msg_len > 4u * 1024u * 1024u) {
            slog("[rtmp] RX message too large: %u\n", st->msg_len);
            return -1;
        }
        if (st->msg_len > st->cap) {
            uint8_t *nb = realloc(st->buf, st->msg_len);
            if (!nb) return -1;
            st->buf = nb;
            st->cap = st->msg_len;
        }

        uint32_t rem = st->msg_len - (uint32_t)st->got;
        uint32_t csz = p->in_chunk_size ? p->in_chunk_size : 128u;
        uint32_t to_read = (rem > csz) ? csz : rem;

        if (to_read > 0) {
            if (io_read_exact(p, st->buf + st->got, to_read) < 0) return -1;
            st->got += to_read;
        }

        /* Send Ack if window exceeded */
        if (p->win_ack_size > 0 && p->bytes_recv - p->last_ack_sent >= p->win_ack_size) {
            p->last_ack_sent = p->bytes_recv;
            pthread_mutex_lock(&p->tx_mtx);
            rtmp_send_ack_locked(p, (uint32_t)p->bytes_recv);
            pthread_mutex_unlock(&p->tx_mtx);
        }

        if (st->got >= st->msg_len) {
            st->got = 0;
            /* Handle protocol control messages transparently */
            if (st->msg_type == RTMP_MSG_SET_CHUNK_SIZE && st->msg_len >= 4) {
                uint32_t nsz = be32_get(st->buf) & 0x7fffffffu;
                if (nsz >= 1 && nsz <= 65536u) p->in_chunk_size = nsz;
                if (return_on_ctrl) return 1;
                continue;
            }
            if (st->msg_type == RTMP_MSG_WIN_ACK_SIZE && st->msg_len >= 4) {
                p->win_ack_size = be32_get(st->buf);
                if (return_on_ctrl) return 1;
                continue;
            }
            if (st->msg_type == RTMP_MSG_SET_PEER_BW && st->msg_len >= 4) {
                uint32_t bw = be32_get(st->buf);
                uint8_t wb[4];
                be32_put(wb, bw);
                pthread_mutex_lock(&p->tx_mtx);
                rtmp_send_msg_locked(p, CSID_PROTOCOL, RTMP_MSG_WIN_ACK_SIZE, 0, 0, wb, 4);
                pthread_mutex_unlock(&p->tx_mtx);
                if (return_on_ctrl) return 1;
                continue;
            }
            if (st->msg_type == RTMP_MSG_USER_CTRL && st->msg_len >= 6) {
                uint16_t ev = be16_get(st->buf);
                if (ev == 6) { /* PingRequest */
                    uint32_t pts = be32_get(st->buf + 2);
                    pthread_mutex_lock(&p->tx_mtx);
                    rtmp_send_pong_locked(p, pts);
                    pthread_mutex_unlock(&p->tx_mtx);
                }
                if (return_on_ctrl) return 1;
                continue;
            }
            if (st->msg_type == RTMP_MSG_ACK || st->msg_type == RTMP_MSG_ABORT) {
                if (return_on_ctrl) return 1;
                continue;
            }

            *out_type = st->msg_type;
            *out_msid = st->msid;
            *out_buf  = st->buf;
            *out_len  = st->msg_len;
            return 0;
        }
    }
}

/* ---- RTMP Handshake ---- */

static int rtmp_handshake(rtmp_pub_t *p) {
    uint8_t c0c1[1537];
    c0c1[0] = 0x03;
    memset(c0c1 + 1, 0, 8); /* time=0, zero=0 */
    if (g_ssl.loaded && g_ssl.RAND_bytes) {
        g_ssl.RAND_bytes(c0c1 + 9, 1528);
    } else {
        uint32_t s = (uint32_t)time(NULL) ^ 0x5a5a1234u;
        for (size_t i = 0; i < 1528; i++) {
            s = s * 1664525u + 1013904223u;
            c0c1[9 + i] = (uint8_t)(s >> 24);
        }
    }
    if (io_write_all(p, c0c1, sizeof(c0c1)) < 0) return -1;

    uint8_t s0 = 0;
    if (io_read_exact(p, &s0, 1) < 0 || s0 != 0x03) return -1;

    uint8_t s1[1536], s2[1536];
    if (io_read_exact(p, s1, sizeof(s1)) < 0) return -1;
    if (io_read_exact(p, s2, sizeof(s2)) < 0) return -1;

    /* Echo S1 as C2 */
    if (io_write_all(p, s1, sizeof(s1)) < 0) return -1;
    return 0;
}

/* Wait for an AMF0 command response matching tx_id (or onStatus if tx_id == 0). */
static int wait_amf_response(rtmp_pub_t *p, uint32_t expect_tx,
                             const char *expect_status,
                             double *out_stream_id,
                             char *err_out, size_t err_cap) {
    for (int iter = 0; iter < 32; iter++) {
        uint8_t mtype = 0;
        uint32_t msid = 0;
        const uint8_t *buf = NULL;
        size_t len = 0;
        if (rtmp_read_msg(p, 0, &mtype, &msid, &buf, &len) < 0) {
            set_err(err_out, err_cap, "connection closed while waiting for server response");
            return -1;
        }
        if (mtype != RTMP_MSG_AMF0_CMD) continue;

        size_t pos = 0;
        char cmd[64] = {0};
        double tx = -1.0;
        if (amf_read_str(buf, len, &pos, cmd, sizeof(cmd)) < 0) continue;
        amf_read_num(buf, len, &pos, &tx);

        if (strcmp(cmd, "_error") == 0) {
            set_err(err_out, err_cap, "RTMP server returned _error (tx=%.0f)", tx);
            return -1;
        }

        if (expect_status) {
            if (strcmp(cmd, "onStatus") == 0) {
                if (mem_contains_str(buf, len, expect_status)) return 0;
                if (mem_contains_str(buf, len, "Failed") ||
                    mem_contains_str(buf, len, "BadName") ||
                    mem_contains_str(buf, len, "Rejected") ||
                    mem_contains_str(buf, len, "Unauthorized")) {
                    set_err(err_out, err_cap, "RTMP publish rejected by server (check stream key)");
                    return -1;
                }
            }
        } else if (strcmp(cmd, "_result") == 0 && (uint32_t)tx == expect_tx) {
            if (out_stream_id) {
                /* createStream _result: cmd, tx, null, stream_id(number) */
                if (pos < len && buf[pos] == 0x05) pos++;
                double sid = 1.0;
                if (amf_read_num(buf, len, &pos, &sid) == 0 && sid >= 1.0)
                    *out_stream_id = sid;
                else
                    *out_stream_id = 1.0;
            }
            return 0;
        }
    }
    set_err(err_out, err_cap, "timed out waiting for RTMP command response");
    return -1;
}

/* ---- Open / Close ---- */

rtmp_pub_t *rtmp_pub_open(const rtmp_pub_cfg_t *cfg, char *err_out, size_t err_cap) {
    if (!cfg || !cfg->url || !cfg->url[0] || !cfg->stream_key || !cfg->stream_key[0]) {
        set_err(err_out, err_cap, "missing RTMP URL or stream key");
        return NULL;
    }

    rtmp_pub_t *p = calloc(1, sizeof(*p));
    if (!p) {
        set_err(err_out, err_cap, "out of memory");
        return NULL;
    }
    p->fd = -1;
    p->out_chunk_size = 128;
    p->in_chunk_size = 128;
    p->stream_id = 1;
    p->audio_codec = cfg->audio_codec;
    pthread_mutex_init(&p->tx_mtx, NULL);

    if (parse_rtmp_url(cfg->url, &p->is_tls,
                       p->host, sizeof(p->host),
                       p->port, sizeof(p->port),
                       p->app, sizeof(p->app),
                       p->tc_url, sizeof(p->tc_url)) < 0) {
        set_err(err_out, err_cap, "invalid RTMP/RTMPS URL");
        goto fail;
    }
    snprintf(p->stream_key, sizeof(p->stream_key), "%s", cfg->stream_key);

    if (p->is_tls && libressl_init() != 0) {
        set_err(err_out, err_cap, "libSceLibreSsl3 init failed: %s", g_ssl_err);
        goto fail;
    }

    /* TCP connect (with IPv4-first + jailbreak DNS sinkhole fallback) */
    uint16_t port_num = (uint16_t)atoi(p->port);
    if (port_num == 0) port_num = p->is_tls ? 443u : 1935u;
    p->fd = https_connect_tcp(p->host, port_num);
    if (p->fd < 0) {
        set_err(err_out, err_cap, "TCP connect failed to %s:%s", p->host, p->port);
        goto fail;
    }

    /* Optional TLS handshake for rtmps:// */
    if (p->is_tls) {
        const void *meth = g_ssl.TLS_client_method();
        p->ssl_ctx = g_ssl.SSL_CTX_new(meth);
        if (!p->ssl_ctx) {
            set_err(err_out, err_cap, "SSL_CTX_new failed");
            goto fail;
        }
        p->ssl = g_ssl.SSL_new(p->ssl_ctx);
        if (!p->ssl) {
            set_err(err_out, err_cap, "SSL_new failed");
            goto fail;
        }
        g_ssl.SSL_set_fd(p->ssl, p->fd);
        g_ssl.SSL_ctrl(p->ssl, LSSL_SSL_CTRL_SET_TLSEXT_HOST, 0, p->host);
        if (g_ssl.SSL_connect(p->ssl) != 1) {
            set_err(err_out, err_cap, "TLS handshake failed with %s:%s", p->host, p->port);
            goto fail;
        }
    }

    slog("[rtmp] connected (%s) to %s:%s/%s\n",
         p->is_tls ? "RTMPS" : "RTMP", p->host, p->port, p->app);

    /* RTMP 1.0 handshake */
    if (rtmp_handshake(p) < 0) {
        set_err(err_out, err_cap, "RTMP handshake failed");
        goto fail;
    }

    /* Set our outgoing chunk size to 4096 */
    if (rtmp_send_set_chunk_size(p, OUT_CHUNK_SIZE) < 0) {
        set_err(err_out, err_cap, "failed sending SetChunkSize");
        goto fail;
    }

    /* Send Enhanced RTMP connect (with fourCcList=["Opus"] + audioFourCcInfoMap) */
    uint8_t abuf[1024];
    amf_buf_t b = { abuf, 0, sizeof(abuf), 0 };
    amf_put_str(&b, "connect");
    amf_put_num(&b, ++p->tx_id); /* tx = 1 */
    amf_obj_begin(&b);
    amf_prop_str(&b, "app", p->app);
    amf_prop_str(&b, "type", "nonprivate");
    amf_prop_str(&b, "flashVer", "FMLE/3.0 (compatible; ps5-broadcast-ng)");
    amf_prop_str(&b, "tcUrl", p->tc_url);
    amf_prop_bool(&b, "fpad", 0);
    amf_prop_num(&b, "capabilities", 15.0);
    amf_prop_num(&b, "audioCodecs", 0x0fff);
    amf_prop_num(&b, "videoCodecs", 0x00ff);
    amf_prop_num(&b, "videoFunction", 1.0);
    if (p->audio_codec == RTMP_AUDIO_OPUS) {
        /* Enhanced RTMP v2 Opus capability signaling */
        amf_put_str_raw(&b, "fourCcList");
        amf_arr_begin(&b, 1);
        amf_put_str(&b, "Opus");
        amf_put_str_raw(&b, "audioFourCcInfoMap");
        amf_obj_begin(&b);
        amf_prop_num(&b, "Opus", 2.0); /* FOURCC_INFO_MASK_CAN_ENCODE */
        amf_obj_end(&b);
    }
    amf_obj_end(&b);

    if (b.err || rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len) < 0) {
        set_err(err_out, err_cap, "failed sending RTMP connect");
        goto fail;
    }
    if (wait_amf_response(p, 1, NULL, NULL, err_out, err_cap) < 0) goto fail;

    /* releaseStream + FCPublish + createStream */
    b.len = 0; b.err = 0;
    amf_put_str(&b, "releaseStream");
    amf_put_num(&b, ++p->tx_id);
    amf_put_null(&b);
    amf_put_str(&b, p->stream_key);
    if (rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len) < 0)
        goto fail;

    b.len = 0; b.err = 0;
    amf_put_str(&b, "FCPublish");
    amf_put_num(&b, ++p->tx_id);
    amf_put_null(&b);
    amf_put_str(&b, p->stream_key);
    if (rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len) < 0)
        goto fail;

    uint32_t cs_tx = ++p->tx_id;
    b.len = 0; b.err = 0;
    amf_put_str(&b, "createStream");
    amf_put_num(&b, cs_tx);
    amf_put_null(&b);
    if (rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len) < 0)
        goto fail;

    double sid = 1.0;
    if (wait_amf_response(p, cs_tx, NULL, &sid, err_out, err_cap) < 0) goto fail;
    p->stream_id = (uint32_t)sid;

    /* publish */
    b.len = 0; b.err = 0;
    amf_put_str(&b, "publish");
    amf_put_num(&b, ++p->tx_id);
    amf_put_null(&b);
    amf_put_str(&b, p->stream_key);
    amf_put_str(&b, "live");
    if (rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, p->stream_id, 0, b.data, b.len) < 0) {
        set_err(err_out, err_cap, "failed sending publish");
        goto fail;
    }
    if (wait_amf_response(p, 0, "NetStream.Publish.Start", NULL, err_out, err_cap) < 0)
        goto fail;

    p->published = 1;

    /* Send @setDataFrame / onMetaData */
    b.len = 0; b.err = 0;
    amf_put_str(&b, "@setDataFrame");
    amf_put_str(&b, "onMetaData");
    amf_ecma_begin(&b, 11);
    amf_prop_num(&b, "width", (double)(cfg->width ? cfg->width : 1920));
    amf_prop_num(&b, "height", (double)(cfg->height ? cfg->height : 1080));
    amf_prop_num(&b, "framerate", (double)(cfg->fps ? cfg->fps : 60));
    amf_prop_num(&b, "videodatarate", (double)(cfg->video_kbps ? cfg->video_kbps : 6000));
    amf_prop_num(&b, "videocodecid", 7.0); /* AVC / H.264 */
    amf_prop_num(&b, "audiodatarate", (double)(cfg->audio_kbps ? cfg->audio_kbps : 128));
    amf_prop_num(&b, "audiosamplerate", 48000.0);
    amf_prop_num(&b, "audiosamplesize", 16.0);
    amf_prop_bool(&b, "stereo", 1);
    amf_prop_num(&b, "audiocodecid",
                 (p->audio_codec == RTMP_AUDIO_OPUS) ? (double)0x4f707573u : 10.0);
    amf_prop_str(&b, "encoder", "ps5-broadcast-ng");
    amf_obj_end(&b);
    if (!b.err) {
        rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_DATA, p->stream_id, 0, b.data, b.len);
    }

    slog("[rtmp] publishing live (stream_id=%u, H.264 + %s)\n",
         p->stream_id, (p->audio_codec == RTMP_AUDIO_OPUS) ? "Enhanced RTMP Opus" : "AAC-LC");
    return p;

fail:
    rtmp_pub_close(p);
    return NULL;
}

void rtmp_pub_close(rtmp_pub_t *p) {
    if (!p) return;
    if (p->published && p->fd >= 0) {
        pthread_mutex_lock(&p->tx_mtx);
        uint8_t abuf[320];
        amf_buf_t b = { abuf, 0, sizeof(abuf), 0 };
        amf_put_str(&b, "FCUnpublish");
        amf_put_num(&b, ++p->tx_id);
        amf_put_null(&b);
        amf_put_str(&b, p->stream_key);
        rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len);

        b.len = 0; b.err = 0;
        amf_put_str(&b, "deleteStream");
        amf_put_num(&b, ++p->tx_id);
        amf_put_null(&b);
        amf_put_num(&b, (double)p->stream_id);
        rtmp_send_msg_locked(p, CSID_COMMAND, RTMP_MSG_AMF0_CMD, 0, 0, b.data, b.len);
        pthread_mutex_unlock(&p->tx_mtx);
    }
    if (p->ssl) g_ssl.SSL_free(p->ssl);
    if (p->ssl_ctx) g_ssl.SSL_CTX_free(p->ssl_ctx);
    if (p->fd >= 0) close(p->fd);
    for (int i = 0; i < MAX_RX_CSIDS; i++) free(p->rx[i].buf);
    free(p->v_scratch);
    pthread_mutex_destroy(&p->tx_mtx);
    free(p);
}

/* ---- H.264 Annex-B -> FLV AVCC ---- */

static int send_avc_seq_hdr_locked(rtmp_pub_t *p, uint32_t ts_ms) {
    if (p->sps_len < 4 || p->pps_len == 0) return 0;
    uint8_t buf[300];
    size_t pos = 0;

    /* FLV VideoTagHeader: keyframe(1)<<4 | AVC(7) = 0x17, AVCPacketType=0, CTS=0 */
    buf[pos++] = 0x17;
    buf[pos++] = 0x00;
    buf[pos++] = 0x00; buf[pos++] = 0x00; buf[pos++] = 0x00;

    /* AVCDecoderConfigurationRecord */
    buf[pos++] = 0x01;          /* configurationVersion */
    buf[pos++] = p->sps[1];     /* AVCProfileIndication */
    buf[pos++] = p->sps[2];     /* profile_compatibility */
    buf[pos++] = p->sps[3];     /* AVCLevelIndication */
    buf[pos++] = 0xff;          /* lengthSizeMinusOne = 3 (4-byte NAL length) */
    buf[pos++] = 0xe1;          /* numOfSequenceParameterSets = 1 */
    be16_put(buf + pos, (uint16_t)p->sps_len); pos += 2;
    memcpy(buf + pos, p->sps, p->sps_len); pos += p->sps_len;
    buf[pos++] = 0x01;          /* numOfPictureParameterSets = 1 */
    be16_put(buf + pos, (uint16_t)p->pps_len); pos += 2;
    memcpy(buf + pos, p->pps, p->pps_len); pos += p->pps_len;

    p->avc_hdr_sent = 1;
    return rtmp_send_msg_locked(p, CSID_VIDEO, RTMP_MSG_VIDEO, p->stream_id, ts_ms, buf, pos);
}

static size_t find_start_code(const uint8_t *buf, size_t len, size_t from, size_t *sc_len) {
    for (size_t i = from; i + 3 <= len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            if (buf[i + 2] == 1) { *sc_len = 3; return i; }
            if (i + 3 < len && buf[i + 2] == 0 && buf[i + 3] == 1) { *sc_len = 4; return i; }
        }
    }
    return len;
}

int rtmp_pub_send_video_annexb(rtmp_pub_t *p,
                               const uint8_t *annexb, size_t len,
                               int is_keyframe, uint32_t ts_ms) {
    if (!p || !annexb || len == 0) return 0;

    /* Wait for the first keyframe before transmitting video */
    if (!p->seen_keyframe) {
        if (!is_keyframe) return 0;
        p->seen_keyframe = 1;
    }

    size_t need = len + 64;
    if (need > p->v_scratch_cap) {
        uint8_t *nb = realloc(p->v_scratch, need);
        if (!nb) return -1;
        p->v_scratch = nb;
        p->v_scratch_cap = need;
    }

    uint8_t *out = p->v_scratch;
    size_t pos = 5; /* reserve FLV VideoTagHeader */
    int sps_pps_changed = 0;
    int has_vcl = 0;

    size_t sc_len = 0;
    size_t i = find_start_code(annexb, len, 0, &sc_len);
    while (i < len) {
        size_t nal_start = i + sc_len;
        size_t next_sc_len = 0;
        size_t next = find_start_code(annexb, len, nal_start, &next_sc_len);
        size_t nal_len = next - nal_start;

        if (nal_len > 0) {
            uint8_t ntype = annexb[nal_start] & 0x1f;
            if (ntype == 7 && nal_len <= sizeof(p->sps)) {
                if (nal_len != p->sps_len || memcmp(p->sps, annexb + nal_start, nal_len) != 0) {
                    memcpy(p->sps, annexb + nal_start, nal_len);
                    p->sps_len = nal_len;
                    sps_pps_changed = 1;
                }
            } else if (ntype == 8 && nal_len <= sizeof(p->pps)) {
                if (nal_len != p->pps_len || memcmp(p->pps, annexb + nal_start, nal_len) != 0) {
                    memcpy(p->pps, annexb + nal_start, nal_len);
                    p->pps_len = nal_len;
                    sps_pps_changed = 1;
                }
            } else if (ntype != 9) { /* skip AUD, pack IDR/non-IDR/SEI */
                if (pos + 4 + nal_len > p->v_scratch_cap) break;
                be32_put(out + pos, (uint32_t)nal_len);
                pos += 4;
                memcpy(out + pos, annexb + nal_start, nal_len);
                pos += nal_len;
                if (ntype == 5 || ntype == 1) has_vcl = 1;
            }
        }
        i = next;
        sc_len = next_sc_len;
    }

    if (!has_vcl) return 0;

    out[0] = is_keyframe ? 0x17 : 0x27;
    out[1] = 0x01; /* AVC NALU */
    out[2] = 0x00; out[3] = 0x00; out[4] = 0x00; /* CTS = 0 (no B-frames) */

    pthread_mutex_lock(&p->tx_mtx);
    int rc = 0;
    if ((!p->avc_hdr_sent || sps_pps_changed) && p->sps_len > 0 && p->pps_len > 0) {
        rc = send_avc_seq_hdr_locked(p, 0);
    }
    if (rc == 0) {
        rc = rtmp_send_msg_locked(p, CSID_VIDEO, RTMP_MSG_VIDEO, p->stream_id, ts_ms, out, pos);
    }
    pthread_mutex_unlock(&p->tx_mtx);
    return rc;
}

/* ---- Standard FLV AAC-LC Audio (48 kHz stereo) ---- */

static int send_aac_seq_hdr_locked(rtmp_pub_t *p, uint32_t ts_ms) {
    /* 0xAF = AAC(10)<<4 | 44kHz(3)<<2 | 16-bit(1)<<1 | Stereo(1)
     * 0x00 = AACPacketType Sequence Header
     * 0x11 0x90 = AudioSpecificConfig: AAC-LC (2), 48000 Hz (idx 3), 2 ch */
    static const uint8_t pkt[4] = { 0xaf, 0x00, 0x11, 0x90 };
    p->audio_hdr_sent = 1;
    return rtmp_send_msg_locked(p, CSID_AUDIO, RTMP_MSG_AUDIO, p->stream_id, ts_ms, pkt, sizeof(pkt));
}

int rtmp_pub_send_audio_aac(rtmp_pub_t *p,
                            const uint8_t *aac, size_t len,
                            uint32_t ts_ms) {
    if (!p || !aac || len == 0 || len > 4090) return 0;

    uint8_t buf[4096];
    buf[0] = 0xaf;
    buf[1] = 0x01; /* AACPacketType: Raw AAC frame data */
    memcpy(buf + 2, aac, len);

    pthread_mutex_lock(&p->tx_mtx);
    int rc = 0;
    if (!p->audio_hdr_sent) {
        rc = send_aac_seq_hdr_locked(p, 0);
    }
    if (rc == 0) {
        rc = rtmp_send_msg_locked(p, CSID_AUDIO, RTMP_MSG_AUDIO, p->stream_id, ts_ms, buf, 2 + len);
    }
    pthread_mutex_unlock(&p->tx_mtx);
    return rc;
}

/* ---- Enhanced RTMP v2 Opus Audio ---- */

static int send_opus_seq_hdr_locked(rtmp_pub_t *p, uint32_t ts_ms) {
    /* 1 byte ExHeader + 4 bytes FourCC("Opus") + 19 bytes RFC 7845 OpusHead = 24 bytes */
    static const uint8_t pkt[24] = {
        (uint8_t)((FLV_SOUND_FMT_EXHEADER << 4) | EXAUDIO_PKT_SEQ_START), /* 0x90 */
        'O', 'p', 'u', 's',
        'O', 'p', 'u', 's', 'H', 'e', 'a', 'd',
        0x01,                   /* version = 1 */
        0x02,                   /* channels = 2 (stereo) */
        0x38, 0x01,             /* pre_skip = 312 (LE) */
        0x80, 0xbb, 0x00, 0x00, /* input_sample_rate = 48000 (LE) */
        0x00, 0x00,             /* output_gain = 0 (LE) */
        0x00                    /* channel_mapping_family = 0 */
    };
    p->audio_hdr_sent = 1;
    return rtmp_send_msg_locked(p, CSID_AUDIO, RTMP_MSG_AUDIO, p->stream_id, ts_ms, pkt, sizeof(pkt));
}

int rtmp_pub_send_audio_opus(rtmp_pub_t *p,
                             const uint8_t *opus, size_t len,
                             uint32_t ts_ms) {
    if (!p || !opus || len == 0 || len > 4000) return 0;

    uint8_t buf[4096];
    buf[0] = (uint8_t)((FLV_SOUND_FMT_EXHEADER << 4) | EXAUDIO_PKT_CODED_FRAMES); /* 0x91 */
    buf[1] = 'O'; buf[2] = 'p'; buf[3] = 'u'; buf[4] = 's';
    memcpy(buf + 5, opus, len);

    pthread_mutex_lock(&p->tx_mtx);
    int rc = 0;
    if (!p->audio_hdr_sent) {
        rc = send_opus_seq_hdr_locked(p, 0);
    }
    if (rc == 0) {
        rc = rtmp_send_msg_locked(p, CSID_AUDIO, RTMP_MSG_AUDIO, p->stream_id, ts_ms, buf, 5 + len);
    }
    pthread_mutex_unlock(&p->tx_mtx);
    return rc;
}

int rtmp_pub_poll_rx(rtmp_pub_t *p) {
    if (!p || p->fd < 0) return -1;
    for (int i = 0; i < 8; i++) {
        int r = io_has_readable(p);
        if (r < 0) return -1;
        if (r == 0) return 0;
        uint8_t mtype = 0;
        uint32_t msid = 0;
        const uint8_t *buf = NULL;
        size_t len = 0;
        int rr = rtmp_read_msg(p, 1, &mtype, &msid, &buf, &len);
        if (rr < 0) return -1;
        if (rr == 1) continue; /* handled protocol control message cleanly */
        if (mtype == RTMP_MSG_AMF0_CMD && buf && len > 3) {
            size_t pos = 0;
            char cmd[64] = {0};
            if (amf_read_str(buf, len, &pos, cmd, sizeof(cmd)) == 0) {
                slog("[rtmp] server cmd: %s (len=%zu)\n", cmd, len);
            }
        }
    }
    return 0;
}

uint64_t rtmp_pub_bytes_sent(const rtmp_pub_t *p) {
    return p ? p->bytes_sent : 0;
}
