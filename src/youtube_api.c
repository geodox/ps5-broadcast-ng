#include "youtube_api.h"
#include "broadcast.h"
#include "https_client.h"
#include "stream_log.h"
#include "vault.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define YT_SCOPE "https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fyoutube"

static pthread_mutex_t g_yt_mtx = PTHREAD_MUTEX_INITIALIZER;
static youtube_auth_state_t g_yt = { .state = "idle" };
static pthread_t  g_yt_thr;
static int        g_yt_running = 0;
static atomic_int g_yt_cancel  = 0;

/* Minimal JSON string/int extractors */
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
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            if (n + 1 < cap) out[n++] = c;
        } else {
            if (n + 1 < cap) out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    return 0;
}

static int jint(const char *j, const char *key, int *out) {
    const char *p = jfind(j, key);
    if (!p) return -1;
    if (*p == '"') p++; /* YouTube returns concurrentViewers as a string e.g. "42" */
    if (!isdigit((unsigned char)*p) && *p != '-') return -1;
    *out = (int)strtol(p, NULL, 10);
    return 0;
}

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t n = 0;
    for (; *src && n + 2 < cap; src++) {
        if (*src == '"' || *src == '\\') { dst[n++] = '\\'; dst[n++] = *src; }
        else if (*src == '\n') { dst[n++] = '\\'; dst[n++] = 'n'; }
        else if (*src == '\r') { dst[n++] = '\\'; dst[n++] = 'r'; }
        else if ((unsigned char)*src >= 0x20) dst[n++] = *src;
    }
    dst[n] = '\0';
}

static void url_encode(const char *src, char *dst, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *src && n + 4 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[n++] = (char)c;
        } else {
            dst[n++] = '%';
            dst[n++] = hex[c >> 4];
            dst[n++] = hex[c & 0xf];
        }
    }
    dst[n] = '\0';
}

static int yt_refresh_token(bng_vault_keys_t *k) {
    if (!k->youtube_client_id[0] || !k->youtube_client_secret[0] || !k->youtube_refresh_token[0])
        return -1;

    char enc_id[384], enc_sec[320], enc_rt[512];
    url_encode(k->youtube_client_id, enc_id, sizeof(enc_id));
    url_encode(k->youtube_client_secret, enc_sec, sizeof(enc_sec));
    url_encode(k->youtube_refresh_token, enc_rt, sizeof(enc_rt));

    char body[1400];
    snprintf(body, sizeof(body),
             "client_id=%s&client_secret=%s&refresh_token=%s&grant_type=refresh_token",
             enc_id, enc_sec, enc_rt);
    memset(enc_sec, 0, sizeof(enc_sec));
    memset(enc_rt, 0, sizeof(enc_rt));

    https_resp_t resp;
    if (https_request("POST", "oauth2.googleapis.com", "/token", NULL,
                      "application/x-www-form-urlencoded", body, &resp) != 0) {
        memset(body, 0, sizeof(body));
        return -1;
    }
    memset(body, 0, sizeof(body));

    int ok = 0;
    if (resp.status == 200 && resp.body) {
        char new_at[256] = {0};
        if (jstr(resp.body, "access_token", new_at, sizeof(new_at)) == 0 && new_at[0]) {
            snprintf(k->youtube_access_token, sizeof(k->youtube_access_token), "%s", new_at);
            ok = 1;
        }
        memset(new_at, 0, sizeof(new_at));
    }
    https_resp_free(&resp);
    if (!ok) return -1;

    bng_status_t st;
    broadcast_get_status(&st);
    snprintf(st.cfg.keys.youtube_access_token, sizeof(st.cfg.keys.youtube_access_token),
             "%s", k->youtube_access_token);
    broadcast_update_config(&st.cfg, 1);
    vault_zero(&st.cfg.keys);
    slog("[yt] refreshed YouTube OAuth access token\n");
    return 0;
}

static int yt_api_call(const char *method, const char *path,
                       const char *content_type, const char *body,
                       bng_vault_keys_t *k, https_resp_t *out) {
    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\r\n", k->youtube_access_token);
    int rc = https_request(method, "www.googleapis.com", path, hdrs, content_type, body, out);
    memset(hdrs, 0, sizeof(hdrs));
    if (rc != 0) return -1;

    if (out->status == 401 && yt_refresh_token(k) == 0) {
        https_resp_free(out);
        snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\r\n", k->youtube_access_token);
        rc = https_request(method, "www.googleapis.com", path, hdrs, content_type, body, out);
        memset(hdrs, 0, sizeof(hdrs));
        return rc;
    }
    return 0;
}

/* Find active (or upcoming) liveBroadcast and extract id, title, description, scheduledStartTime, privacyStatus. */
static int yt_find_broadcast(bng_vault_keys_t *k,
                             char *bid_out, size_t bid_cap,
                             char *title_out, size_t title_cap,
                             char *desc_out, size_t desc_cap,
                             char *sched_out, size_t sched_cap,
                             char *priv_out, size_t priv_cap) {
    static const char *statuses[2] = { "active", "upcoming" };
    for (int i = 0; i < 2; i++) {
        char path[200];
        snprintf(path, sizeof(path),
                 "/youtube/v3/liveBroadcasts?part=id,snippet,status&broadcastStatus=%s&mine=true&maxResults=1",
                 statuses[i]);
        https_resp_t resp;
        if (yt_api_call("GET", path, NULL, NULL, k, &resp) != 0) continue;
        int found = 0;
        if (resp.status == 200 && resp.body) {
            const char *items = strstr(resp.body, "\"items\"");
            const char *obj = items ? strchr(items, '{') : NULL;
            if (obj && bid_out && jstr(obj, "id", bid_out, bid_cap) == 0 && bid_out[0]) {
                const char *sn = strstr(obj, "\"snippet\"");
                const char *st = strstr(obj, "\"status\"");
                if (title_out && sn) jstr(sn, "title", title_out, title_cap);
                if (desc_out && sn)  jstr(sn, "description", desc_out, desc_cap);
                if (sched_out && sn) jstr(sn, "scheduledStartTime", sched_out, sched_cap);
                if (priv_out && st)  jstr(st, "privacyStatus", priv_out, priv_cap);
                found = 1;
            }
        }
        https_resp_free(&resp);
        if (found) return 0;
    }
    return -1;
}

typedef struct yt_poll_args {
    char client_id[160];
    char client_secret[128];
    char device_code[256];
    int  interval;
    int  expires_in;
} yt_poll_args_t;

static void *yt_poll_thread(void *arg) {
    yt_poll_args_t *pa = (yt_poll_args_t *)arg;
    int interval = pa->interval > 0 ? pa->interval : 5;
    time_t deadline = time(NULL) + (pa->expires_in > 0 ? pa->expires_in : 1800);

    char access_tok[256] = {0}, refresh_tok[256] = {0};
    int authed = 0;

    char enc_id[384], enc_sec[320], enc_dc[512];
    url_encode(pa->client_id, enc_id, sizeof(enc_id));
    url_encode(pa->client_secret, enc_sec, sizeof(enc_sec));
    url_encode(pa->device_code, enc_dc, sizeof(enc_dc));

    while (!atomic_load(&g_yt_cancel) && time(NULL) < deadline) {
        for (int s = 0; s < interval && !atomic_load(&g_yt_cancel); s++) {
            sleep(1);
        }
        if (atomic_load(&g_yt_cancel)) break;

        char body[1400];
        snprintf(body, sizeof(body),
                 "client_id=%s&client_secret=%s&device_code=%s"
                 "&grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code",
                 enc_id, enc_sec, enc_dc);

        https_resp_t resp;
        if (https_request("POST", "oauth2.googleapis.com", "/token", NULL,
                          "application/x-www-form-urlencoded", body, &resp) != 0) {
            memset(body, 0, sizeof(body));
            continue;
        }
        memset(body, 0, sizeof(body));

        if (resp.status == 200 && resp.body) {
            if (jstr(resp.body, "access_token", access_tok, sizeof(access_tok)) == 0 && access_tok[0]) {
                jstr(resp.body, "refresh_token", refresh_tok, sizeof(refresh_tok));
                authed = 1;
            }
            https_resp_free(&resp);
            break;
        }

        if (resp.body) {
            if (strstr(resp.body, "authorization_pending")) {
                https_resp_free(&resp);
                continue;
            }
            if (strstr(resp.body, "slow_down")) {
                interval += 5;
                https_resp_free(&resp);
                continue;
            }
            char emsg[128] = "YouTube authorization failed or expired";
            jstr(resp.body, "error_description", emsg, sizeof(emsg));
            if (!emsg[0]) jstr(resp.body, "error", emsg, sizeof(emsg));
            pthread_mutex_lock(&g_yt_mtx);
            snprintf(g_yt.state, sizeof(g_yt.state), "error");
            snprintf(g_yt.error, sizeof(g_yt.error), "%s", emsg);
            pthread_mutex_unlock(&g_yt_mtx);
            slog("[yt] device auth error: %s\n", emsg);
        }
        https_resp_free(&resp);
        break;
    }

    memset(enc_sec, 0, sizeof(enc_sec));
    memset(enc_dc, 0, sizeof(enc_dc));

    if (!authed) {
        if (!atomic_load(&g_yt_cancel) && time(NULL) >= deadline) {
            pthread_mutex_lock(&g_yt_mtx);
            snprintf(g_yt.state, sizeof(g_yt.state), "error");
            snprintf(g_yt.error, sizeof(g_yt.error), "Device code expired");
            pthread_mutex_unlock(&g_yt_mtx);
        }
        memset(pa, 0, sizeof(*pa));
        free(pa);
        return NULL;
    }

    /* Fetch channel name, default stream key, and active/upcoming broadcast ID */
    char channel[128] = {0}, skey[256] = {0}, bid[64] = {0};
    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\r\n", access_tok);

    https_resp_t cresp;
    if (https_request("GET", "www.googleapis.com",
                      "/youtube/v3/channels?part=snippet&mine=true",
                      hdrs, NULL, NULL, &cresp) == 0) {
        if (cresp.status == 200 && cresp.body) {
            const char *sn = strstr(cresp.body, "\"snippet\"");
            if (sn) jstr(sn, "title", channel, sizeof(channel));
        }
        https_resp_free(&cresp);
    }

    https_resp_t sresp;
    if (https_request("GET", "www.googleapis.com",
                      "/youtube/v3/liveStreams?part=cdn&mine=true&maxResults=5",
                      hdrs, NULL, NULL, &sresp) == 0) {
        if (sresp.status == 200 && sresp.body) {
            const char *ii = strstr(sresp.body, "\"ingestionInfo\"");
            if (ii) jstr(ii, "streamName", skey, sizeof(skey));
        }
        https_resp_free(&sresp);
    }

    /* Try to cache an active/upcoming broadcast ID */
    https_resp_t bresp;
    if (https_request("GET", "www.googleapis.com",
                      "/youtube/v3/liveBroadcasts?part=id&broadcastStatus=upcoming&mine=true&maxResults=1",
                      hdrs, NULL, NULL, &bresp) == 0) {
        if (bresp.status == 200 && bresp.body) {
            const char *items = strstr(bresp.body, "\"items\"");
            const char *obj = items ? strchr(items, '{') : NULL;
            if (obj) jstr(obj, "id", bid, sizeof(bid));
        }
        https_resp_free(&bresp);
    }
    memset(hdrs, 0, sizeof(hdrs));

    /* Save everything into encrypted vault.bin */
    bng_status_t st;
    broadcast_get_status(&st);
    snprintf(st.cfg.keys.youtube_client_id, sizeof(st.cfg.keys.youtube_client_id), "%s", pa->client_id);
    snprintf(st.cfg.keys.youtube_client_secret, sizeof(st.cfg.keys.youtube_client_secret), "%s", pa->client_secret);
    snprintf(st.cfg.keys.youtube_access_token, sizeof(st.cfg.keys.youtube_access_token), "%s", access_tok);
    snprintf(st.cfg.keys.youtube_refresh_token, sizeof(st.cfg.keys.youtube_refresh_token), "%s", refresh_tok);
    snprintf(st.cfg.keys.youtube_channel_name, sizeof(st.cfg.keys.youtube_channel_name), "%s", channel);
    if (bid[0]) {
        snprintf(st.cfg.keys.youtube_broadcast_id, sizeof(st.cfg.keys.youtube_broadcast_id), "%s", bid);
    }
    int got_key = skey[0] ? 1 : 0;
    if (got_key) {
        snprintf(st.cfg.keys.youtube_key, sizeof(st.cfg.keys.youtube_key), "%s", skey);
    }
    broadcast_update_config(&st.cfg, 1);
    vault_zero(&st.cfg.keys);

    memset(access_tok, 0, sizeof(access_tok));
    memset(refresh_tok, 0, sizeof(refresh_tok));
    memset(skey, 0, sizeof(skey));

    pthread_mutex_lock(&g_yt_mtx);
    snprintf(g_yt.state, sizeof(g_yt.state), "linked");
    snprintf(g_yt.channel, sizeof(g_yt.channel), "%s", channel);
    g_yt.user_code[0] = '\0';
    g_yt.verification_uri[0] = '\0';
    g_yt.error[0] = '\0';
    pthread_mutex_unlock(&g_yt_mtx);

    slog("[yt] linked YouTube channel='%s' (stream_key_fetched=%d, broadcast_id=%s)\n",
         channel[0] ? channel : "unknown", got_key, bid[0] ? bid : "none");
    dng_notify("YouTube linked: %s", channel[0] ? channel : "OK");
    memset(pa, 0, sizeof(*pa));
    free(pa);
    return NULL;
}

int youtube_api_start_device_auth(const char *client_id, const char *client_secret,
                                  char *err_out, size_t err_cap) {
    if (!client_id || !client_id[0])         client_id     = BNG_DEFAULT_YT_CLIENT_ID;
    if (!client_secret || !client_secret[0]) client_secret = BNG_DEFAULT_YT_CLIENT_SECRET;

    if (!client_id[0] || !client_secret[0]) {
        if (err_out && err_cap)
            snprintf(err_out, err_cap, "YouTube OAuth Client-ID and Client-Secret are required");
        return -1;
    }

    youtube_api_cancel_auth();

    char enc_id[384];
    url_encode(client_id, enc_id, sizeof(enc_id));
    char body[640];
    snprintf(body, sizeof(body), "client_id=%s&scope=%s", enc_id, YT_SCOPE);

    https_resp_t resp;
    if (https_request("POST", "oauth2.googleapis.com", "/device/code", NULL,
                      "application/x-www-form-urlencoded", body, &resp) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not reach oauth2.googleapis.com");
        return -1;
    }

    if (resp.status != 200 || !resp.body) {
        char emsg[128] = "Google rejected device auth request (check Client-ID)";
        if (resp.body) {
            if (jstr(resp.body, "error_description", emsg, sizeof(emsg)) != 0 || !emsg[0])
                jstr(resp.body, "error", emsg, sizeof(emsg));
        }
        https_resp_free(&resp);
        if (err_out && err_cap) snprintf(err_out, err_cap, "%s", emsg);
        return -1;
    }

    yt_poll_args_t *pa = calloc(1, sizeof(*pa));
    if (!pa) { https_resp_free(&resp); return -1; }
    snprintf(pa->client_id, sizeof(pa->client_id), "%s", client_id);
    snprintf(pa->client_secret, sizeof(pa->client_secret), "%s", client_secret);

    char ucode[32] = {0}, vuri[256] = {0};
    jstr(resp.body, "device_code", pa->device_code, sizeof(pa->device_code));
    jstr(resp.body, "user_code", ucode, sizeof(ucode));
    if (jstr(resp.body, "verification_url", vuri, sizeof(vuri)) != 0 || !vuri[0])
        jstr(resp.body, "verification_uri", vuri, sizeof(vuri));
    jint(resp.body, "interval", &pa->interval);
    jint(resp.body, "expires_in", &pa->expires_in);
    https_resp_free(&resp);

    if (!pa->device_code[0] || !ucode[0]) {
        memset(pa, 0, sizeof(*pa));
        free(pa);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid response from oauth2.googleapis.com");
        return -1;
    }
    if (!vuri[0]) snprintf(vuri, sizeof(vuri), "https://www.google.com/device");

    pthread_mutex_lock(&g_yt_mtx);
    snprintf(g_yt.state, sizeof(g_yt.state), "pending");
    snprintf(g_yt.user_code, sizeof(g_yt.user_code), "%s", ucode);
    snprintf(g_yt.verification_uri, sizeof(g_yt.verification_uri), "%s", vuri);
    g_yt.error[0] = '\0';
    atomic_store(&g_yt_cancel, 0);
    if (pthread_create(&g_yt_thr, NULL, yt_poll_thread, pa) != 0) {
        snprintf(g_yt.state, sizeof(g_yt.state), "error");
        snprintf(g_yt.error, sizeof(g_yt.error), "Failed to spawn auth thread");
        pthread_mutex_unlock(&g_yt_mtx);
        memset(pa, 0, sizeof(*pa));
        free(pa);
        return -1;
    }
    g_yt_running = 1;
    pthread_mutex_unlock(&g_yt_mtx);

    slog("[yt] device auth started: code=%s uri=%s\n", ucode, vuri);
    return 0;
}

void youtube_api_cancel_auth(void) {
    atomic_store(&g_yt_cancel, 1);
    pthread_mutex_lock(&g_yt_mtx);
    int run = g_yt_running;
    pthread_t thr = g_yt_thr;
    g_yt_running = 0;
    pthread_mutex_unlock(&g_yt_mtx);
    if (run) pthread_join(thr, NULL);
}

void youtube_api_get_auth_state(youtube_auth_state_t *out) {
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_yt_mtx);
    *out = g_yt;
    pthread_mutex_unlock(&g_yt_mtx);

    if (strcmp(out->state, "pending") != 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        if (st.cfg.keys.youtube_access_token[0]) {
            snprintf(out->state, sizeof(out->state), "linked");
            snprintf(out->channel, sizeof(out->channel), "%s", st.cfg.keys.youtube_channel_name);
        } else if (strcmp(out->state, "linked") == 0) {
            snprintf(out->state, sizeof(out->state), "idle");
            out->channel[0] = '\0';
        }
        vault_zero(&st.cfg.keys);
    }
}

void youtube_api_unlink(void) {
    youtube_api_cancel_auth();
    bng_status_t st;
    broadcast_get_status(&st);
    memset(st.cfg.keys.youtube_access_token, 0, sizeof(st.cfg.keys.youtube_access_token));
    memset(st.cfg.keys.youtube_refresh_token, 0, sizeof(st.cfg.keys.youtube_refresh_token));
    memset(st.cfg.keys.youtube_channel_name, 0, sizeof(st.cfg.keys.youtube_channel_name));
    memset(st.cfg.keys.youtube_broadcast_id, 0, sizeof(st.cfg.keys.youtube_broadcast_id));
    broadcast_update_config(&st.cfg, 0);
    vault_zero(&st.cfg.keys);

    pthread_mutex_lock(&g_yt_mtx);
    memset(&g_yt, 0, sizeof(g_yt));
    snprintf(g_yt.state, sizeof(g_yt.state), "idle");
    pthread_mutex_unlock(&g_yt_mtx);
    slog("[yt] unlinked YouTube OAuth account\n");
}

int youtube_api_set_broadcast_meta(const char *title, const char *description,
                                   const char *privacy, char *err_out, size_t err_cap) {
    bng_status_t st;
    broadcast_get_status(&st);
    bng_vault_keys_t k = st.cfg.keys;
    vault_zero(&st.cfg.keys);

    if (!k.youtube_access_token[0]) {
        vault_zero(&k);
        if (err_out && err_cap) snprintf(err_out, err_cap, "YouTube account not linked");
        return -1;
    }

    char bid[64] = {0}, cur_title[160] = {0}, cur_desc[512] = {0}, cur_sched[64] = {0}, cur_priv[24] = {0};
    if (yt_find_broadcast(&k, bid, sizeof(bid), cur_title, sizeof(cur_title),
                          cur_desc, sizeof(cur_desc), cur_sched, sizeof(cur_sched),
                          cur_priv, sizeof(cur_priv)) != 0 || !bid[0]) {
        vault_zero(&k);
        if (err_out && err_cap)
            snprintf(err_out, err_cap, "No active or upcoming YouTube live broadcast found (enable Live in YouTube Studio)");
        return -1;
    }

    const char *use_title = (title && title[0]) ? title : (cur_title[0] ? cur_title : "PS5 Live Stream");
    const char *use_desc  = (description && description[0]) ? description : cur_desc;
    const char *use_priv  = (privacy && (strcmp(privacy, "public") == 0 ||
                                         strcmp(privacy, "unlisted") == 0 ||
                                         strcmp(privacy, "private") == 0))
                            ? privacy : (cur_priv[0] ? cur_priv : "public");

    char esc_t[320], esc_d[1024];
    json_escape(use_title, esc_t, sizeof(esc_t));
    json_escape(use_desc, esc_d, sizeof(esc_d));

    char body[2048];
    if (cur_sched[0]) {
        snprintf(body, sizeof(body),
                 "{\"id\":\"%s\",\"snippet\":{\"title\":\"%s\",\"description\":\"%s\","
                 "\"scheduledStartTime\":\"%s\"},\"status\":{\"privacyStatus\":\"%s\"}}",
                 bid, esc_t, esc_d, cur_sched, use_priv);
    } else {
        snprintf(body, sizeof(body),
                 "{\"id\":\"%s\",\"snippet\":{\"title\":\"%s\",\"description\":\"%s\"},"
                 "\"status\":{\"privacyStatus\":\"%s\"}}",
                 bid, esc_t, esc_d, use_priv);
    }

    https_resp_t resp;
    int rc = yt_api_call("PUT", "/youtube/v3/liveBroadcasts?part=snippet,status",
                         "application/json", body, &k, &resp);
    vault_zero(&k);
    if (rc != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed to reach www.googleapis.com");
        return -1;
    }
    int ok = (resp.status >= 200 && resp.status < 300);
    if (!ok && err_out && err_cap) {
        char emsg[128] = "YouTube rejected broadcast update";
        if (resp.body) jstr(resp.body, "message", emsg, sizeof(emsg));
        snprintf(err_out, err_cap, "%s (HTTP %d)", emsg, resp.status);
    }
    https_resp_free(&resp);
    if (ok) {
        /* Cache discovered broadcast ID */
        bng_status_t st2;
        broadcast_get_status(&st2);
        if (strcmp(st2.cfg.keys.youtube_broadcast_id, bid) != 0) {
            snprintf(st2.cfg.keys.youtube_broadcast_id, sizeof(st2.cfg.keys.youtube_broadcast_id), "%s", bid);
            broadcast_update_config(&st2.cfg, 1);
        }
        vault_zero(&st2.cfg.keys);
        slog("[yt] updated YouTube broadcast %s (title='%s', privacy=%s)\n", bid, use_title, use_priv);
    }
    return ok ? 0 : -1;
}

int youtube_api_fetch_viewers(void) {
    bng_status_t st;
    broadcast_get_status(&st);
    bng_vault_keys_t k = st.cfg.keys;
    vault_zero(&st.cfg.keys);

    if (!k.youtube_access_token[0]) {
        vault_zero(&k);
        return -1;
    }

    char bid[64] = {0};
    snprintf(bid, sizeof(bid), "%s", k.youtube_broadcast_id);
    if (!bid[0]) {
        if (yt_find_broadcast(&k, bid, sizeof(bid), NULL, 0, NULL, 0, NULL, 0, NULL, 0) != 0 || !bid[0]) {
            vault_zero(&k);
            return -1;
        }
        bng_status_t st2;
        broadcast_get_status(&st2);
        snprintf(st2.cfg.keys.youtube_broadcast_id, sizeof(st2.cfg.keys.youtube_broadcast_id), "%s", bid);
        broadcast_update_config(&st2.cfg, 1);
        vault_zero(&st2.cfg.keys);
    }

    char path[160];
    snprintf(path, sizeof(path), "/youtube/v3/videos?part=liveStreamingDetails&id=%s", bid);
    https_resp_t resp;
    int rc = yt_api_call("GET", path, NULL, NULL, &k, &resp);
    vault_zero(&k);
    if (rc != 0) return -1;

    int viewers = -1;
    if (resp.status == 200 && resp.body) {
        if (jint(resp.body, "concurrentViewers", &viewers) != 0) viewers = 0;
    }
    https_resp_free(&resp);
    return viewers;
}

int youtube_api_refresh_stream_key(char *err_out, size_t err_cap) {
    bng_status_t st;
    broadcast_get_status(&st);
    bng_vault_keys_t k = st.cfg.keys;
    vault_zero(&st.cfg.keys);

    if (!k.youtube_access_token[0]) {
        vault_zero(&k);
        if (err_out && err_cap) snprintf(err_out, err_cap, "YouTube account not linked");
        return -1;
    }

    https_resp_t sresp;
    int rc = yt_api_call("GET", "/youtube/v3/liveStreams?part=cdn&mine=true&maxResults=5",
                         NULL, NULL, &k, &sresp);
    if (rc != 0) {
        vault_zero(&k);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed to reach www.googleapis.com");
        return -1;
    }

    char skey[256] = {0};
    slog("[yt] liveStreams HTTP %d (len=%zu)\n", sresp.status, sresp.body_len);
    if (sresp.status == 200 && sresp.body) {
        const char *ii = strstr(sresp.body, "\"ingestionInfo\"");
        if (ii) jstr(ii, "streamName", skey, sizeof(skey));
    } else if (err_out && err_cap) {
        char emsg[128] = "YouTube live streaming not enabled yet";
        if (sresp.body) jstr(sresp.body, "message", emsg, sizeof(emsg));
        snprintf(err_out, err_cap, "%s", emsg);
    }
    int ls_status = sresp.status;
    https_resp_free(&sresp);

    /* If channel is enabled (HTTP 200) but has 0 liveStreams yet, create a reusable one! */
    if (!skey[0] && ls_status == 200) {
        slog("[yt] no existing liveStream — creating reusable 'PS5 Broadcast' stream via API\n");
        const char *cbody =
            "{\"snippet\":{\"title\":\"PS5 Broadcast\"},"
            "\"cdn\":{\"frameRate\":\"variable\",\"ingestionType\":\"rtmp\",\"resolution\":\"variable\"}}";
        https_resp_t cresp;
        if (yt_api_call("POST", "/youtube/v3/liveStreams?part=snippet,cdn",
                        "application/json", cbody, &k, &cresp) == 0) {
            slog("[yt] create liveStream HTTP %d\n", cresp.status);
            if ((cresp.status == 200 || cresp.status == 201) && cresp.body) {
                const char *ii = strstr(cresp.body, "\"ingestionInfo\"");
                if (ii) jstr(ii, "streamName", skey, sizeof(skey));
            } else if (err_out && err_cap && cresp.body) {
                char emsg[128] = "Failed creating YouTube liveStream";
                jstr(cresp.body, "message", emsg, sizeof(emsg));
                snprintf(err_out, err_cap, "%s", emsg);
            }
            https_resp_free(&cresp);
        }
    }

    if (!skey[0]) {
        vault_zero(&k);
        if (err_out && err_cap && !err_out[0])
            snprintf(err_out, err_cap, "No YouTube stream key found (enable Live in YouTube Studio)");
        return -1;
    }

    char bid[64] = {0};
    yt_find_broadcast(&k, bid, sizeof(bid), NULL, 0, NULL, 0, NULL, 0, NULL, 0);
    vault_zero(&k);

    bng_status_t st2;
    broadcast_get_status(&st2);
    snprintf(st2.cfg.keys.youtube_key, sizeof(st2.cfg.keys.youtube_key), "%s", skey);
    if (bid[0]) {
        snprintf(st2.cfg.keys.youtube_broadcast_id, sizeof(st2.cfg.keys.youtube_broadcast_id), "%s", bid);
    }
    broadcast_update_config(&st2.cfg, 1);
    vault_zero(&st2.cfg.keys);
    memset(skey, 0, sizeof(skey));

    slog("[yt] fetched YouTube stream key (broadcast_id=%s)\n", bid[0] ? bid : "none");
    return 0;
}

int youtube_api_prepare_broadcast(const char *title, const char *privacy) {
    bng_status_t st;
    broadcast_get_status(&st);
    bng_vault_keys_t k = st.cfg.keys;
    vault_zero(&st.cfg.keys);

    if (!k.youtube_access_token[0]) {
        vault_zero(&k);
        return -1;
    }

    /* 1. Find our liveStream ID (and stream key if missing) */
    char sid[96] = {0}, skey[256] = {0};
    https_resp_t sresp;
    if (yt_api_call("GET", "/youtube/v3/liveStreams?part=id,cdn&mine=true&maxResults=5",
                    NULL, NULL, &k, &sresp) == 0) {
        if (sresp.status == 200 && sresp.body) {
            const char *items = strstr(sresp.body, "\"items\"");
            const char *obj = items ? strchr(items, '{') : NULL;
            if (obj) {
                jstr(obj, "id", sid, sizeof(sid));
                const char *ii = strstr(obj, "\"ingestionInfo\"");
                if (ii) jstr(ii, "streamName", skey, sizeof(skey));
            }
        }
        https_resp_free(&sresp);
    }

    if (!sid[0]) {
        const char *cbody =
            "{\"snippet\":{\"title\":\"PS5 Broadcast\"},"
            "\"cdn\":{\"frameRate\":\"variable\",\"ingestionType\":\"rtmp\",\"resolution\":\"variable\"}}";
        https_resp_t cresp;
        if (yt_api_call("POST", "/youtube/v3/liveStreams?part=id,snippet,cdn",
                        "application/json", cbody, &k, &cresp) == 0) {
            if ((cresp.status == 200 || cresp.status == 201) && cresp.body) {
                jstr(cresp.body, "id", sid, sizeof(sid));
                const char *ii = strstr(cresp.body, "\"ingestionInfo\"");
                if (ii) jstr(ii, "streamName", skey, sizeof(skey));
            }
            https_resp_free(&cresp);
        }
    }

    if (!sid[0]) {
        slog("[yt] prepare_broadcast: could not find or create liveStream\n");
        vault_zero(&k);
        return -1;
    }

    /* 2. Check for existing active/upcoming broadcast, else create one with autoStart + autoStop */
    char bid[64] = {0};
    if (yt_find_broadcast(&k, bid, sizeof(bid), NULL, 0, NULL, 0, NULL, 0, NULL, 0) != 0 || !bid[0]) {
        time_t now = time(NULL);
        struct tm gmt;
        gmtime_r(&now, &gmt);
        char iso[40];
        strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &gmt);

        const char *use_t = (title && title[0]) ? title : "PS5 Live Stream";
        const char *use_p = (privacy && (strcmp(privacy, "public") == 0 ||
                                         strcmp(privacy, "unlisted") == 0 ||
                                         strcmp(privacy, "private") == 0))
                            ? privacy : "public";
        char esc_t[320], body[1024];
        json_escape(use_t, esc_t, sizeof(esc_t));
        snprintf(body, sizeof(body),
                 "{\"snippet\":{\"title\":\"%s\",\"scheduledStartTime\":\"%s\"},"
                 "\"status\":{\"privacyStatus\":\"%s\",\"selfDeclaredMadeForKids\":false},"
                 "\"contentDetails\":{\"enableAutoStart\":true,\"enableAutoStop\":true}}",
                 esc_t, iso, use_p);

        https_resp_t bresp;
        if (yt_api_call("POST", "/youtube/v3/liveBroadcasts?part=id,snippet,status,contentDetails",
                        "application/json", body, &k, &bresp) == 0) {
            slog("[yt] create liveBroadcast HTTP %d\n", bresp.status);
            if ((bresp.status == 200 || bresp.status == 201) && bresp.body) {
                jstr(bresp.body, "id", bid, sizeof(bid));
            } else if (bresp.body) {
                slog("[yt] create liveBroadcast err: %.240s\n", bresp.body);
            }
            https_resp_free(&bresp);
        }
    }

    if (!bid[0]) {
        vault_zero(&k);
        return -1;
    }

    /* 3. Bind broadcast to our liveStream so pushing RTMPS transitions it to LIVE automatically */
    char bpath[256];
    snprintf(bpath, sizeof(bpath),
             "/youtube/v3/liveBroadcasts/bind?id=%s&streamId=%s&part=id", bid, sid);
    https_resp_t bind_resp;
    if (yt_api_call("POST", bpath, "application/json", "{}", &k, &bind_resp) == 0) {
        slog("[yt] bind broadcast %s -> stream %s HTTP %d\n", bid, sid, bind_resp.status);
        https_resp_free(&bind_resp);
    }
    vault_zero(&k);

    /* Save broadcast_id (and stream key if we didn't have it) into vault.bin */
    bng_status_t st2;
    broadcast_get_status(&st2);
    snprintf(st2.cfg.keys.youtube_broadcast_id, sizeof(st2.cfg.keys.youtube_broadcast_id), "%s", bid);
    if (skey[0] && !st2.cfg.keys.youtube_key[0]) {
        snprintf(st2.cfg.keys.youtube_key, sizeof(st2.cfg.keys.youtube_key), "%s", skey);
    }
    broadcast_update_config(&st2.cfg, 1);
    vault_zero(&st2.cfg.keys);
    memset(skey, 0, sizeof(skey));

    slog("[yt] broadcast ready: https://youtube.com/watch?v=%s\n", bid);
    return 0;
}
