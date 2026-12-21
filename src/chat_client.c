#include "chat_client.h"
#include "broadcast.h"
#include "https_client.h"
#include "libressl_dyn.h"
#include "stream_log.h"
#include "vault.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_chat_mtx = PTHREAD_MUTEX_INITIALIZER;
static bng_chat_msg_t  g_msgs[BNG_CHAT_MAX_MSGS];
static size_t          g_head = 0;
static size_t          g_count = 0;
static uint64_t        g_next_id = 1;

static atomic_int g_chat_stop = 0;
static pthread_t  g_tw_thr, g_yt_thr, g_fb_thr;
static int        g_tw_running = 0, g_yt_running = 0, g_fb_running = 0;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void chat_push(const char *platform, const char *author, const char *text) {
    if (!author || !author[0] || !text || !text[0]) return;
    uint64_t now = mono_ms();

    pthread_mutex_lock(&g_chat_mtx);
    size_t slot = (g_head + g_count) % BNG_CHAT_MAX_MSGS;
    if (g_count == BNG_CHAT_MAX_MSGS) {
        g_head = (g_head + 1) % BNG_CHAT_MAX_MSGS;
    } else {
        g_count++;
    }
    bng_chat_msg_t *m = &g_msgs[slot];
    m->id = g_next_id++;
    snprintf(m->platform, sizeof(m->platform), "%s", platform);
    snprintf(m->author, sizeof(m->author), "%s", author);
    snprintf(m->text, sizeof(m->text), "%s", text);
    m->ts_ms = now;
    pthread_mutex_unlock(&g_chat_mtx);
}

/* ---- Twitch IRC over TLS (irc.chat.twitch.tv:6697) ---- */

static int ssl_send_str(void *ssl, const char *s) {
    size_t len = strlen(s), off = 0;
    while (off < len) {
        int n = g_ssl.SSL_write(ssl, s + off, (int)(len - off));
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static void parse_twitch_irc_line(void *ssl, char *line) {
    if (strncmp(line, "PING ", 5) == 0) {
        char pong[256];
        snprintf(pong, sizeof(pong), "PONG %s\r\n", line + 5);
        ssl_send_str(ssl, pong);
        return;
    }
    char *priv = strstr(line, " PRIVMSG #");
    if (!priv) return;
    char *msg = strstr(priv + 10, " :");
    if (!msg) return;
    msg += 2;

    char author[64] = {0};
    /* Prefer display-name from IRCv3 tags if present */
    if (line[0] == '@') {
        const char *dn = strstr(line, "display-name=");
        if (dn) {
            dn += 13;
            size_t n = 0;
            while (dn[n] && dn[n] != ';' && dn[n] != ' ' && n + 1 < sizeof(author)) {
                author[n] = dn[n];
                n++;
            }
            author[n] = '\0';
        }
    }
    if (!author[0]) {
        const char *bang = strchr(line, '!');
        const char *start = (line[0] == '@') ? strchr(line, ' ') : line;
        if (start && *start == ' ') start++;
        if (start && *start == ':') start++;
        if (start && bang && bang > start) {
            size_t n = (size_t)(bang - start);
            if (n >= sizeof(author)) n = sizeof(author) - 1;
            memcpy(author, start, n);
            author[n] = '\0';
        }
    }
    if (author[0] && msg[0]) {
        chat_push("twitch", author, msg);
    }
}

static void *twitch_chat_thread(void *arg) {
    (void)arg;
    bng_status_t st;
    broadcast_get_status(&st);
    char channel[64] = {0};
    snprintf(channel, sizeof(channel), "%s", st.cfg.keys.twitch_login);
    vault_zero(&st.cfg.keys);

    if (!channel[0]) {
        slog("[chat:tw] skipping Twitch chat (no linked Twitch login)\n");
        return NULL;
    }
    for (char *p = channel; *p; p++) *p = (char)tolower((unsigned char)*p);

    if (libressl_init() != 0) return NULL;

    while (!atomic_load(&g_chat_stop)) {
        int fd = https_connect_tcp("irc.chat.twitch.tv", 6697);
        if (fd < 0) {
            for (int i = 0; i < 50 && !atomic_load(&g_chat_stop); i++) usleep(100000);
            continue;
        }
        /* Short 1s read timeout so stop signal exits quickly */
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        void *ctx = g_ssl.SSL_CTX_new(g_ssl.TLS_client_method());
        void *ssl = ctx ? g_ssl.SSL_new(ctx) : NULL;
        if (!ctx || !ssl) {
            if (ssl) g_ssl.SSL_free(ssl);
            if (ctx) g_ssl.SSL_CTX_free(ctx);
            close(fd);
            break;
        }
        g_ssl.SSL_set_fd(ssl, fd);
        g_ssl.SSL_ctrl(ssl, LSSL_SSL_CTRL_SET_TLSEXT_HOST, 0, (void *)"irc.chat.twitch.tv");
        if (g_ssl.SSL_connect(ssl) != 1) {
            g_ssl.SSL_free(ssl);
            g_ssl.SSL_CTX_free(ctx);
            close(fd);
            for (int i = 0; i < 50 && !atomic_load(&g_chat_stop); i++) usleep(100000);
            continue;
        }

        char join_cmd[256];
        snprintf(join_cmd, sizeof(join_cmd),
                 "CAP REQ :twitch.tv/tags\r\n"
                 "NICK justinfan%u\r\n"
                 "JOIN #%s\r\n",
                 (unsigned)(10000 + (mono_ms() % 89999)), channel);
        if (ssl_send_str(ssl, join_cmd) == 0) {
            slog("[chat:tw] joined #%s\n", channel);
            char buf[4096];
            size_t used = 0;
            while (!atomic_load(&g_chat_stop)) {
                int n = g_ssl.SSL_read(ssl, buf + used, (int)(sizeof(buf) - used - 1));
                if (n > 0) {
                    used += (size_t)n;
                    buf[used] = '\0';
                    char *nl;
                    while ((nl = strstr(buf, "\r\n")) != NULL) {
                        *nl = '\0';
                        parse_twitch_irc_line(ssl, buf);
                        size_t rem = used - (size_t)((nl + 2) - buf);
                        memmove(buf, nl + 2, rem);
                        used = rem;
                        buf[used] = '\0';
                    }
                    if (used >= sizeof(buf) - 2) used = 0;
                } else {
                    /* Timeout (EAGAIN/EWOULDBLOCK) -> keep looping; real EOF/error -> reconnect */
                    if (n == 0) break;
                }
            }
        }

        g_ssl.SSL_free(ssl);
        g_ssl.SSL_CTX_free(ctx);
        close(fd);
        for (int i = 0; i < 30 && !atomic_load(&g_chat_stop); i++) usleep(100000);
    }
    return NULL;
}

/* ---- YouTube Live Chat API poller ---- */

static const char *jfind(const char *j, const char *key) {
    if (!j) return NULL;
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int jstr(const char *j, const char *key, char *out, size_t cap) {
    const char *p = jfind(j, key);
    if (!p || *p != '"') return -1;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p;
            if (c == 'n') c = ' ';
            else if (c == 'r') c = ' ';
            if (n + 1 < cap) out[n++] = c;
        } else {
            if (n + 1 < cap) out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    return 0;
}

static void *youtube_chat_thread(void *arg) {
    (void)arg;
    bng_status_t st;
    broadcast_get_status(&st);
    char tok[256] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.youtube_access_token);
    vault_zero(&st.cfg.keys);
    if (!tok[0]) return NULL;

    /* Find active broadcast's liveChatId */
    char hdrs[384], chat_id[160] = {0};
    snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\r\n", tok);

    for (int tries = 0; tries < 6 && !atomic_load(&g_chat_stop) && !chat_id[0]; tries++) {
        https_resp_t resp;
        if (https_request("GET", "www.googleapis.com",
                          "/youtube/v3/liveBroadcasts?part=snippet&broadcastStatus=active&mine=true&maxResults=1",
                          hdrs, NULL, NULL, &resp) == 0) {
            if (resp.status == 200 && resp.body) {
                jstr(resp.body, "liveChatId", chat_id, sizeof(chat_id));
            }
            https_resp_free(&resp);
        }
        if (!chat_id[0]) {
            for (int i = 0; i < 100 && !atomic_load(&g_chat_stop); i++) usleep(100000);
        }
    }

    if (!chat_id[0]) {
        memset(tok, 0, sizeof(tok));
        memset(hdrs, 0, sizeof(hdrs));
        return NULL;
    }

    slog("[chat:yt] polling YouTube liveChatId=%s\n", chat_id);
    char page_tok[256] = {0};
    int first_page = 1;

    while (!atomic_load(&g_chat_stop)) {
        char path[640];
        if (page_tok[0]) {
            snprintf(path, sizeof(path),
                     "/youtube/v3/liveChat/messages?liveChatId=%s&part=snippet,authorDetails&pageToken=%s",
                     chat_id, page_tok);
        } else {
            snprintf(path, sizeof(path),
                     "/youtube/v3/liveChat/messages?liveChatId=%s&part=snippet,authorDetails",
                     chat_id);
        }

        https_resp_t resp;
        int wait_ms = 10000;
        if (https_request("GET", "www.googleapis.com", path, hdrs, NULL, NULL, &resp) == 0) {
            if (resp.status == 200 && resp.body) {
                jstr(resp.body, "nextPageToken", page_tok, sizeof(page_tok));
                const char *pm = jfind(resp.body, "pollingIntervalMillis");
                if (pm && isdigit((unsigned char)*pm)) {
                    int v = atoi(pm);
                    if (v > wait_ms) wait_ms = v;
                }
                if (!first_page) {
                    const char *p = strstr(resp.body, "\"items\"");
                    while (p && (p = strstr(p, "\"displayMessage\"")) != NULL) {
                        char text[256] = {0}, author[64] = {0};
                        jstr(p, "displayMessage", text, sizeof(text));
                        const char *ad = strstr(p, "\"authorDetails\"");
                        if (ad) jstr(ad, "displayName", author, sizeof(author));
                        if (author[0] && text[0]) chat_push("youtube", author, text);
                        p += 16;
                    }
                }
                first_page = 0;
            }
            https_resp_free(&resp);
        }

        int steps = wait_ms / 100;
        if (steps < 50) steps = 50;
        for (int i = 0; i < steps && !atomic_load(&g_chat_stop); i++) usleep(100000);
    }

    memset(tok, 0, sizeof(tok));
    memset(hdrs, 0, sizeof(hdrs));
    return NULL;
}

static void *facebook_chat_thread(void *arg) {
    (void)arg;
    bng_status_t st;
    broadcast_get_status(&st);
    char tok[512] = {0}, vid[64] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.facebook_access_token);
    snprintf(vid, sizeof(vid), "%s", st.cfg.keys.facebook_video_id);
    vault_zero(&st.cfg.keys);
    if (!tok[0] || !vid[0]) return NULL;

    char seen_ids[32][64];
    size_t seen_pos = 0, seen_cnt = 0;
    int first_page = 1;

    slog("[chat:fb] polling comments for live_video=%s\n", vid);
    while (!atomic_load(&g_chat_stop)) {
        char path[1400];
        snprintf(path, sizeof(path),
                 "/v21.0/%s/comments?order=reverse_chronological&limit=10&fields=id,from%%7Bname%%7D,message&access_token=%s",
                 vid, tok);
        int fb_wait = 100; /* 10s default */
        https_resp_t resp = {0};
        if (https_request("GET", "graph.facebook.com", path, NULL, NULL, NULL, &resp) == 0) {
            if (resp.status == 429 || resp.status == 403) {
                fb_wait = 300; /* back off to 30s on rate limit */
            } else if (resp.status == 200 && resp.body) {
                const char *p = resp.body;
                while ((p = strstr(p, "\"message\"")) != NULL) {
                    /* Extract message */
                    const char *mp = p + 9;
                    while (*mp == ' ' || *mp == ':') mp++;
                    char msg[256] = {0}, cid[64] = {0}, author[64] = "Viewer";
                    if (*mp == '"') {
                        mp++;
                        size_t mn = 0;
                        while (*mp && *mp != '"') {
                            if (*mp == '\\' && mp[1]) mp++;
                            if (mn + 1 < sizeof(msg)) msg[mn++] = *mp;
                            mp++;
                        }
                        msg[mn] = '\0';
                    }
                    /* Look nearby for id and from.name */
                    const char *win = (p > resp.body + 256) ? (p - 256) : resp.body;
                    const char *ip = strstr(win, "\"id\":\"");
                    if (ip && ip < p + 256) {
                        ip += 6;
                        size_t in = 0;
                        while (*ip && *ip != '"' && in + 1 < sizeof(cid)) cid[in++] = *ip++;
                        cid[in] = '\0';
                    }
                    const char *np = strstr(win, "\"name\":\"");
                    if (np && np < p + 256) {
                        np += 8;
                        size_t nn = 0;
                        while (*np && *np != '"' && nn + 1 < sizeof(author)) author[nn++] = *np++;
                        author[nn] = '\0';
                    }
                    int dup = 0;
                    if (cid[0]) {
                        for (size_t si = 0; si < seen_cnt; si++) {
                            if (strcmp(seen_ids[si], cid) == 0) { dup = 1; break; }
                        }
                        if (!dup) {
                            snprintf(seen_ids[seen_pos], sizeof(seen_ids[seen_pos]), "%s", cid);
                            seen_pos = (seen_pos + 1) % 32;
                            if (seen_cnt < 32) seen_cnt++;
                        }
                    }
                    if (!dup && !first_page && msg[0]) {
                        chat_push("facebook", author, msg);
                    }
                    p += 9;
                }
                first_page = 0;
            }
            https_resp_free(&resp);
        }
        for (int i = 0; i < fb_wait && !atomic_load(&g_chat_stop); i++) usleep(100000);
    }
    memset(tok, 0, sizeof(tok));
    return NULL;
}

void chat_client_start(int twitch_enabled, int youtube_enabled, int facebook_enabled) {
    chat_client_stop();
    atomic_store(&g_chat_stop, 0);
    if (twitch_enabled) {
        if (pthread_create(&g_tw_thr, NULL, twitch_chat_thread, NULL) == 0) g_tw_running = 1;
    }
    if (youtube_enabled) {
        if (pthread_create(&g_yt_thr, NULL, youtube_chat_thread, NULL) == 0) g_yt_running = 1;
    }
    if (facebook_enabled) {
        if (pthread_create(&g_fb_thr, NULL, facebook_chat_thread, NULL) == 0) g_fb_running = 1;
    }
}

void chat_client_stop(void) {
    atomic_store(&g_chat_stop, 1);
    if (g_tw_running) { pthread_join(g_tw_thr, NULL); g_tw_running = 0; }
    if (g_yt_running) { pthread_join(g_yt_thr, NULL); g_yt_running = 0; }
    if (g_fb_running) { pthread_join(g_fb_thr, NULL); g_fb_running = 0; }
}

size_t chat_client_get_messages(bng_chat_msg_t *out, size_t max_out) {
    pthread_mutex_lock(&g_chat_mtx);
    size_t n = g_count < max_out ? g_count : max_out;
    size_t start = (g_count > n) ? (g_head + (g_count - n)) % BNG_CHAT_MAX_MSGS : g_head;
    for (size_t i = 0; i < n; i++) {
        out[i] = g_msgs[(start + i) % BNG_CHAT_MAX_MSGS];
    }
    pthread_mutex_unlock(&g_chat_mtx);
    return n;
}

void chat_client_clear(void) {
    pthread_mutex_lock(&g_chat_mtx);
    g_head = 0;
    g_count = 0;
    pthread_mutex_unlock(&g_chat_mtx);
}
