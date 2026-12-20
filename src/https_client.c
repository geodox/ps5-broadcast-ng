#include "https_client.h"
#include "libressl_dyn.h"
#include "stream_log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

static int ssl_write_all(void *ssl, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int chunk = (len - off > 16384u) ? 16384 : (int)(len - off);
        int n = g_ssl.SSL_write(ssl, buf + off, chunk);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static char *decode_chunked(const char *src, size_t len, size_t *out_len) {
    char *out = malloc(len + 1);
    if (!out) return NULL;
    size_t pos = 0, w = 0;
    while (pos < len) {
        const char *eol = strstr(src + pos, "\r\n");
        if (!eol) break;
        size_t csz = (size_t)strtoul(src + pos, NULL, 16);
        pos = (size_t)(eol - src) + 2;
        if (csz == 0) break;
        if (pos + csz > len) csz = len - pos;
        memcpy(out + w, src + pos, csz);
        w += csz;
        pos += csz;
        if (pos + 2 <= len && src[pos] == '\r' && src[pos + 1] == '\n') pos += 2;
    }
    out[w] = '\0';
    *out_len = w;
    return out;
}

static int is_sinkhole_v4(uint32_t ip_net) {
    uint32_t h = ntohl(ip_net);
    return (h == 0u) || ((h >> 24) == 127u);
}

/* Tiny UDP DNS A-record fallback (1.1.1.1 -> 8.8.8.8) used ONLY when the PS5's
 * jailbreak/PSN-blocking DNS sinkholes an API host (e.g. googleapis.com -> 0.0.0.0).
 */
static int dns_fallback_a(const char *host, struct in_addr *out) {
    static const char *servers[2] = { "1.1.1.1", "8.8.8.8" };
    uint8_t q[512];
    memset(q, 0, sizeof(q));
    q[0] = 0x42; q[1] = 0x4e; /* ID */
    q[2] = 0x01; q[3] = 0x00; /* RD=1 */
    q[4] = 0x00; q[5] = 0x01; /* QDCOUNT=1 */

    size_t pos = 12;
    const char *p = host;
    while (*p && pos + 64 < sizeof(q)) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        if (llen == 0 || llen > 63) return -1;
        q[pos++] = (uint8_t)llen;
        memcpy(q + pos, p, llen);
        pos += llen;
        if (!dot) break;
        p = dot + 1;
    }
    q[pos++] = 0;             /* root label */
    q[pos++] = 0; q[pos++] = 1; /* QTYPE=A */
    q[pos++] = 0; q[pos++] = 1; /* QCLASS=IN */

    for (int si = 0; si < 2; si++) {
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) continue;
        struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, servers[si], &dst.sin_addr);

        if (sendto(s, q, pos, 0, (struct sockaddr *)&dst, sizeof(dst)) != (ssize_t)pos) {
            close(s);
            continue;
        }
        uint8_t r[512];
        ssize_t rn = recv(s, r, sizeof(r), 0);
        close(s);
        if (rn < 12 || r[0] != q[0] || r[1] != q[1]) continue;
        uint16_t ancount = (uint16_t)((r[6] << 8) | r[7]);
        size_t off = pos;
        for (uint16_t ai = 0; ai < ancount && off + 12 <= (size_t)rn; ai++) {
            /* Skip NAME (pointer or labels) */
            if ((r[off] & 0xC0) == 0xC0) {
                off += 2;
            } else {
                while (off < (size_t)rn && r[off] != 0) off += (size_t)r[off] + 1;
                off++;
            }
            if (off + 10 > (size_t)rn) break;
            uint16_t rtype  = (uint16_t)((r[off] << 8) | r[off + 1]);
            uint16_t rclass = (uint16_t)((r[off + 2] << 8) | r[off + 3]);
            uint16_t rdlen  = (uint16_t)((r[off + 8] << 8) | r[off + 9]);
            off += 10;
            if (off + rdlen > (size_t)rn) break;
            if (rtype == 1 && rclass == 1 && rdlen == 4) {
                uint32_t ip_net;
                memcpy(&ip_net, r + off, 4);
                if (!is_sinkhole_v4(ip_net)) {
                    out->s_addr = ip_net;
                    return 0;
                }
            }
            off += rdlen;
        }
    }
    return -1;
}

static int connect_tcp_v4(struct in_addr addr, uint16_t port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr = addr;
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0) return s;
    close(s);
    return -1;
}

int https_connect_tcp(const char *host, uint16_t port) {
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)port);

    struct addrinfo hints, *res = NULL, *rp = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int gai_rc = getaddrinfo(host, pstr, &hints, &res);

    int fd = -1;
    int saw_sinkhole = 0;
    char last_ip[64] = "?";
    if (gai_rc == 0 && res) {
        for (rp = res; rp; rp = rp->ai_next) {
            if (rp->ai_family == AF_INET) {
                struct in_addr a = ((struct sockaddr_in *)rp->ai_addr)->sin_addr;
                inet_ntop(AF_INET, &a, last_ip, sizeof(last_ip));
                if (is_sinkhole_v4(a.s_addr)) {
                    saw_sinkhole = 1;
                    continue;
                }
                fd = connect_tcp_v4(a, port);
                if (fd >= 0) break;
            }
        }
        freeaddrinfo(res);
    }

    if (fd < 0 && (saw_sinkhole || gai_rc != 0)) {
        struct in_addr fb;
        if (dns_fallback_a(host, &fb) == 0) {
            inet_ntop(AF_INET, &fb, last_ip, sizeof(last_ip));
            fd = connect_tcp_v4(fb, port);
            if (fd >= 0 && saw_sinkhole) {
                slog("[net] %s was sinkholed by PS5 DNS; resolved via fallback -> %s\n", host, last_ip);
            }
        }
    }
    if (fd < 0) {
        slog("[net] connect failed for %s:%u (%s, errno=%d)\n", host, (unsigned)port, last_ip, errno);
    }
    return fd;
}

int https_request(const char *method,
                  const char *host,
                  const char *path,
                  const char *extra_headers,
                  const char *content_type,
                  const char *body,
                  https_resp_t *resp) {
    memset(resp, 0, sizeof(*resp));
    if (libressl_init() != 0) {
        slog("[https] libressl_init failed: %s\n", g_ssl_err);
        return -1;
    }

    int fd = https_connect_tcp(host, 443);
    if (fd < 0) return -1;

    void *ctx = g_ssl.SSL_CTX_new(g_ssl.TLS_client_method());
    void *ssl = ctx ? g_ssl.SSL_new(ctx) : NULL;
    if (!ctx || !ssl) {
        if (ssl) g_ssl.SSL_free(ssl);
        if (ctx) g_ssl.SSL_CTX_free(ctx);
        close(fd);
        return -1;
    }

    g_ssl.SSL_set_fd(ssl, fd);
    g_ssl.SSL_ctrl(ssl, LSSL_SSL_CTRL_SET_TLSEXT_HOST, 0, (void *)host);
    if (g_ssl.SSL_connect(ssl) != 1) {
        slog("[https] TLS handshake failed for %s\n", host);
        g_ssl.SSL_free(ssl);
        g_ssl.SSL_CTX_free(ctx);
        close(fd);
        return -1;
    }

    size_t blen = body ? strlen(body) : 0;
    char req[4096];
    int rlen = snprintf(req, sizeof(req),
        "%s %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: ps5-broadcast-ng\r\n"
        "Accept: application/json\r\n"
        "Connection: close\r\n"
        "%s%s%s"
        "%s"
        "Content-Length: %zu\r\n\r\n",
        method, path, host,
        content_type ? "Content-Type: " : "",
        content_type ? content_type : "",
        content_type ? "\r\n" : "",
        extra_headers ? extra_headers : "",
        blen);

    int ok = (rlen > 0 && (size_t)rlen < sizeof(req) &&
              ssl_write_all(ssl, req, (size_t)rlen) == 0 &&
              (blen == 0 || ssl_write_all(ssl, body, blen) == 0));

    size_t cap = 16384, got = 0;
    char *raw = ok ? malloc(cap) : NULL;
    if (raw) {
        for (;;) {
            if (got + 4096 > cap) {
                if (cap >= 256u * 1024u) break;
                cap *= 2;
                char *nb = realloc(raw, cap);
                if (!nb) { ok = 0; break; }
                raw = nb;
            }
            int n = g_ssl.SSL_read(ssl, raw + got, (int)(cap - got - 1));
            if (n <= 0) break;
            got += (size_t)n;
        }
        raw[got] = '\0';
    } else {
        ok = 0;
    }

    g_ssl.SSL_free(ssl);
    g_ssl.SSL_CTX_free(ctx);
    close(fd);

    if (!ok || got < 12) {
        slog("[https] read/write failed for %s (ok=%d got=%zu)\n", host, ok, got);
        free(raw);
        return -1;
    }

    /* Parse HTTP status + headers/body split */
    int code = 0;
    sscanf(raw, "HTTP/%*d.%*d %d", &code);
    resp->status = code;

    char *sep = strstr(raw, "\r\n\r\n");
    if (!sep) {
        free(raw);
        return -1;
    }
    *sep = '\0';
    const char *bstart = sep + 4;
    size_t bl = got - (size_t)(bstart - raw);

    int is_chunked = (strstr(raw, "Transfer-Encoding: chunked") != NULL ||
                      strstr(raw, "transfer-encoding: chunked") != NULL);
    if (is_chunked) {
        resp->body = decode_chunked(bstart, bl, &resp->body_len);
    } else {
        resp->body = malloc(bl + 1);
        if (resp->body) {
            memcpy(resp->body, bstart, bl);
            resp->body[bl] = '\0';
            resp->body_len = bl;
        }
    }
    free(raw);
    return resp->body ? 0 : -1;
}

void https_resp_free(https_resp_t *resp) {
    if (!resp) return;
    free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
    resp->status = 0;
}
