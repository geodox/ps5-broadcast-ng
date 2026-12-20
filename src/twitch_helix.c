#include "twitch_helix.h"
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

#define TWITCH_SCOPES "channel%3Amanage%3Abroadcast%20channel%3Aread%3Astream_key"

static pthread_mutex_t g_auth_mtx = PTHREAD_MUTEX_INITIALIZER;
static twitch_auth_state_t g_auth = { .state = "idle" };
static pthread_t  g_poll_thr;
static int        g_poll_running = 0;
static atomic_int g_poll_cancel  = 0;

/* Minimal JSON string/int extractors */
static const char *jfind(const char *j, const char *key) {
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
    if (!p || (!isdigit((unsigned char)*p) && *p != '-')) return -1;
    *out = (int)strtol(p, NULL, 10);
    return 0;
}

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t n = 0;
    for (; *src && n + 2 < cap; src++) {
        if (*src == '"' || *src == '\\') { dst[n++] = '\\'; dst[n++] = *src; }
        else if (*src == '\n') { dst[n++] = '\\'; dst[n++] = 'n'; }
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

static int helix_refresh_token(bng_vault_keys_t *k) {
    if (!k->twitch_client_id[0] || !k->twitch_refresh_token[0]) return -1;

    char enc_rt[512];
    url_encode(k->twitch_refresh_token, enc_rt, sizeof(enc_rt));

    char body[768];
    snprintf(body, sizeof(body),
             "client_id=%s&grant_type=refresh_token&refresh_token=%s",
             k->twitch_client_id, enc_rt);

    https_resp_t resp;
    if (https_request("POST", "id.twitch.tv", "/oauth2/token", NULL,
                      "application/x-www-form-urlencoded", body, &resp) != 0) {
        return -1;
    }
    int ok = 0;
    if (resp.status == 200 && resp.body) {
        char new_at[256] = {0}, new_rt[256] = {0};
        if (jstr(resp.body, "access_token", new_at, sizeof(new_at)) == 0 && new_at[0]) {
            snprintf(k->twitch_access_token, sizeof(k->twitch_access_token), "%s", new_at);
            if (jstr(resp.body, "refresh_token", new_rt, sizeof(new_rt)) == 0 && new_rt[0]) {
                snprintf(k->twitch_refresh_token, sizeof(k->twitch_refresh_token), "%s", new_rt);
            }
            ok = 1;
        }
        memset(new_at, 0, sizeof(new_at));
        memset(new_rt, 0, sizeof(new_rt));
    }
    https_resp_free(&resp);

    if (ok) {
        bng_status_t st;
        broadcast_get_status(&st);
        snprintf(st.cfg.keys.twitch_access_token, sizeof(st.cfg.keys.twitch_access_token),
                 "%s", k->twitch_access_token);
        snprintf(st.cfg.keys.twitch_refresh_token, sizeof(st.cfg.keys.twitch_refresh_token),
                 "%s", k->twitch_refresh_token);
        broadcast_update_config(&st.cfg, 1);
        vault_zero(&st.cfg.keys);
        slog("[helix] refreshed Twitch OAuth token\n");
        return 0;
    }
    slog("[helix] failed to refresh Twitch OAuth token\n");
    return -1;
}

static int helix_api_call(const char *method, const char *path,
                          const char *json_body, https_resp_t *resp) {
    bng_status_t st;
    broadcast_get_status(&st);
    bng_vault_keys_t k = st.cfg.keys;
    vault_zero(&st.cfg.keys);

    if (!k.twitch_client_id[0] || !k.twitch_access_token[0]) {
        vault_zero(&k);
        return -1;
    }

    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs),
             "Client-Id: %s\r\nAuthorization: Bearer %s\r\n",
             k.twitch_client_id, k.twitch_access_token);

    int rc = https_request(method, "api.twitch.tv", path, hdrs,
                           json_body ? "application/json" : NULL, json_body, resp);
    if (rc == 0 && resp->status == 401 && helix_refresh_token(&k) == 0) {
        https_resp_free(resp);
        snprintf(hdrs, sizeof(hdrs),
                 "Client-Id: %s\r\nAuthorization: Bearer %s\r\n",
                 k.twitch_client_id, k.twitch_access_token);
        rc = https_request(method, "api.twitch.tv", path, hdrs,
                           json_body ? "application/json" : NULL, json_body, resp);
    }
    memset(hdrs, 0, sizeof(hdrs));
    vault_zero(&k);
    return rc;
}

typedef struct poll_args {
    char client_id[64];
    char device_code[128];
    int  interval;
    int  expires_in;
} poll_args_t;

static void *device_poll_thread(void *arg) {
    poll_args_t *pa = (poll_args_t *)arg;
    int interval = (pa->interval >= 2 && pa->interval <= 30) ? pa->interval : 5;
    int deadline = (int)time(NULL) + (pa->expires_in > 0 ? pa->expires_in : 600);

    char body[512];
    snprintf(body, sizeof(body),
             "client_id=%s&scopes=%s&device_code=%s&grant_type=urn:ietf:params:oauth:grant-type:device_code",
             pa->client_id, TWITCH_SCOPES, pa->device_code);

    char access_tok[256] = {0}, refresh_tok[256] = {0};
    int authed = 0;

    while (!atomic_load(&g_poll_cancel) && (int)time(NULL) < deadline) {
        for (int s = 0; s < interval * 10 && !atomic_load(&g_poll_cancel); s++)
            usleep(100000);
        if (atomic_load(&g_poll_cancel)) break;

        https_resp_t resp;
        if (https_request("POST", "id.twitch.tv", "/oauth2/token", NULL,
                          "application/x-www-form-urlencoded", body, &resp) != 0) {
            continue;
        }
        if (resp.status == 200 && resp.body &&
            jstr(resp.body, "access_token", access_tok, sizeof(access_tok)) == 0 && access_tok[0]) {
            jstr(resp.body, "refresh_token", refresh_tok, sizeof(refresh_tok));
            authed = 1;
            https_resp_free(&resp);
            break;
        }
        if (resp.body && strstr(resp.body, "authorization_pending")) {
            https_resp_free(&resp);
            continue;
        }
        if (resp.body && strstr(resp.body, "slow_down")) {
            interval += 2;
            https_resp_free(&resp);
            continue;
        }
        char emsg[128] = "Device authorization denied or expired";
        if (resp.body) jstr(resp.body, "message", emsg, sizeof(emsg));
        https_resp_free(&resp);
        pthread_mutex_lock(&g_auth_mtx);
        snprintf(g_auth.state, sizeof(g_auth.state), "error");
        snprintf(g_auth.error, sizeof(g_auth.error), "%s", emsg);
        pthread_mutex_unlock(&g_auth_mtx);
        free(pa);
        return NULL;
    }

    if (!authed) {
        pthread_mutex_lock(&g_auth_mtx);
        if (!atomic_load(&g_poll_cancel)) {
            snprintf(g_auth.state, sizeof(g_auth.state), "error");
            snprintf(g_auth.error, sizeof(g_auth.error), "Device code expired");
        } else {
            snprintf(g_auth.state, sizeof(g_auth.state), "idle");
        }
        pthread_mutex_unlock(&g_auth_mtx);
        free(pa);
        return NULL;
    }

    /* Fetch broadcaster_id + login via GET /helix/users */
    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs),
             "Client-Id: %s\r\nAuthorization: Bearer %s\r\n",
             pa->client_id, access_tok);

    char bid[32] = {0}, login[64] = {0}, skey[256] = {0};
    https_resp_t uresp;
    if (https_request("GET", "api.twitch.tv", "/helix/users", hdrs, NULL, NULL, &uresp) == 0) {
        if (uresp.status == 200 && uresp.body) {
            jstr(uresp.body, "id", bid, sizeof(bid));
            jstr(uresp.body, "login", login, sizeof(login));
        }
        https_resp_free(&uresp);
    }

    /* Auto-fetch stream key via GET /helix/streams/key?broadcaster_id=... */
    if (bid[0]) {
        char kpath[96];
        snprintf(kpath, sizeof(kpath), "/helix/streams/key?broadcaster_id=%s", bid);
        https_resp_t kresp;
        if (https_request("GET", "api.twitch.tv", kpath, hdrs, NULL, NULL, &kresp) == 0) {
            if (kresp.status == 200 && kresp.body) {
                jstr(kresp.body, "stream_key", skey, sizeof(skey));
            }
            https_resp_free(&kresp);
        }
    }
    memset(hdrs, 0, sizeof(hdrs));

    /* Save everything into encrypted vault.bin */
    bng_status_t st;
    broadcast_get_status(&st);
    snprintf(st.cfg.keys.twitch_client_id, sizeof(st.cfg.keys.twitch_client_id), "%s", pa->client_id);
    snprintf(st.cfg.keys.twitch_access_token, sizeof(st.cfg.keys.twitch_access_token), "%s", access_tok);
    snprintf(st.cfg.keys.twitch_refresh_token, sizeof(st.cfg.keys.twitch_refresh_token), "%s", refresh_tok);
    snprintf(st.cfg.keys.twitch_broadcaster_id, sizeof(st.cfg.keys.twitch_broadcaster_id), "%s", bid);
    snprintf(st.cfg.keys.twitch_login, sizeof(st.cfg.keys.twitch_login), "%s", login);
    if (skey[0]) {
        snprintf(st.cfg.keys.twitch_key, sizeof(st.cfg.keys.twitch_key), "%s", skey);
    }
    broadcast_update_config(&st.cfg, 1);
    vault_zero(&st.cfg.keys);

    int got_key = skey[0] ? 1 : 0;
    memset(access_tok, 0, sizeof(access_tok));
    memset(refresh_tok, 0, sizeof(refresh_tok));
    memset(skey, 0, sizeof(skey));

    pthread_mutex_lock(&g_auth_mtx);
    snprintf(g_auth.state, sizeof(g_auth.state), "linked");
    snprintf(g_auth.login, sizeof(g_auth.login), "%s", login);
    g_auth.user_code[0] = '\0';
    g_auth.verification_uri[0] = '\0';
    g_auth.error[0] = '\0';
    pthread_mutex_unlock(&g_auth_mtx);

    slog("[helix] linked Twitch account (broadcaster_id=%s, stream_key_fetched=%d)\n",
         bid, got_key);
    dng_notify("Twitch linked: %s", login[0] ? login : "OK");
    free(pa);
    return NULL;
}

int twitch_helix_start_device_auth(const char *client_id, char *err_out, size_t err_cap) {
    if (!client_id || !client_id[0]) {
        client_id = BNG_DEFAULT_TWITCH_CLIENT_ID;
    }

    twitch_helix_cancel_auth();

    char body[256];
    snprintf(body, sizeof(body), "client_id=%s&scopes=%s", client_id, TWITCH_SCOPES);

    https_resp_t resp;
    if (https_request("POST", "id.twitch.tv", "/oauth2/device", NULL,
                      "application/x-www-form-urlencoded", body, &resp) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not reach id.twitch.tv");
        return -1;
    }

    if (resp.status != 200 || !resp.body) {
        char emsg[128] = "Twitch rejected device auth request (check Client-ID)";
        if (resp.body) jstr(resp.body, "message", emsg, sizeof(emsg));
        https_resp_free(&resp);
        if (err_out && err_cap) snprintf(err_out, err_cap, "%s", emsg);
        return -1;
    }

    poll_args_t *pa = calloc(1, sizeof(*pa));
    if (!pa) { https_resp_free(&resp); return -1; }
    snprintf(pa->client_id, sizeof(pa->client_id), "%s", client_id);

    char ucode[32] = {0}, vuri[256] = {0};
    jstr(resp.body, "device_code", pa->device_code, sizeof(pa->device_code));
    jstr(resp.body, "user_code", ucode, sizeof(ucode));
    jstr(resp.body, "verification_uri", vuri, sizeof(vuri));
    jint(resp.body, "interval", &pa->interval);
    jint(resp.body, "expires_in", &pa->expires_in);
    https_resp_free(&resp);

    if (!pa->device_code[0] || !ucode[0]) {
        free(pa);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid response from id.twitch.tv");
        return -1;
    }
    if (!vuri[0]) snprintf(vuri, sizeof(vuri), "https://www.twitch.tv/activate");

    pthread_mutex_lock(&g_auth_mtx);
    snprintf(g_auth.state, sizeof(g_auth.state), "pending");
    snprintf(g_auth.user_code, sizeof(g_auth.user_code), "%s", ucode);
    snprintf(g_auth.verification_uri, sizeof(g_auth.verification_uri), "%s", vuri);
    g_auth.error[0] = '\0';
    pthread_mutex_unlock(&g_auth_mtx);

    atomic_store(&g_poll_cancel, 0);
    if (pthread_create(&g_poll_thr, NULL, device_poll_thread, pa) != 0) {
        free(pa);
        return -1;
    }
    g_poll_running = 1;
    slog("[helix] Twitch device auth started (code=%s)\n", ucode);
    dng_notify("Twitch code: %s\ntwitch.tv/activate", ucode);
    return 0;
}

void twitch_helix_cancel_auth(void) {
    atomic_store(&g_poll_cancel, 1);
    if (g_poll_running) {
        pthread_join(g_poll_thr, NULL);
        g_poll_running = 0;
    }
}

void twitch_helix_get_auth_state(twitch_auth_state_t *out) {
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_auth_mtx);
    *out = g_auth;
    pthread_mutex_unlock(&g_auth_mtx);

    if (strcmp(out->state, "pending") != 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        if (st.cfg.keys.twitch_access_token[0] && st.cfg.keys.twitch_broadcaster_id[0]) {
            snprintf(out->state, sizeof(out->state), "linked");
            snprintf(out->login, sizeof(out->login), "%s", st.cfg.keys.twitch_login);
        }
        vault_zero(&st.cfg.keys);
    }
}

void twitch_helix_unlink(void) {
    twitch_helix_cancel_auth();
    bng_status_t st;
    broadcast_get_status(&st);
    st.cfg.keys.twitch_access_token[0]   = '\0';
    st.cfg.keys.twitch_refresh_token[0]  = '\0';
    st.cfg.keys.twitch_broadcaster_id[0] = '\0';
    st.cfg.keys.twitch_login[0]          = '\0';
    broadcast_update_config(&st.cfg, 0);
    vault_zero(&st.cfg.keys);

    pthread_mutex_lock(&g_auth_mtx);
    memset(&g_auth, 0, sizeof(g_auth));
    snprintf(g_auth.state, sizeof(g_auth.state), "idle");
    pthread_mutex_unlock(&g_auth_mtx);
    slog("[helix] unlinked Twitch OAuth account\n");
}

int twitch_helix_set_channel_info(const char *title, const char *game_name,
                                  char *err_out, size_t err_cap) {
    int has_title = (title && title[0]);
    int has_game  = (game_name && game_name[0]);
    if (!has_title && !has_game) return -1;

    bng_status_t st;
    broadcast_get_status(&st);
    char bid[32];
    snprintf(bid, sizeof(bid), "%s", st.cfg.keys.twitch_broadcaster_id);
    int has_tok = (st.cfg.keys.twitch_access_token[0] != '\0');
    vault_zero(&st.cfg.keys);

    if (!has_tok || !bid[0]) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Link Twitch account (Helix OAuth) first");
        return -1;
    }

    /* Resolve optional game_name -> Twitch game_id via GET /helix/games?name=... */
    char gid[32] = {0};
    if (has_game) {
        char enc_g[256], gpath[320];
        url_encode(game_name, enc_g, sizeof(enc_g));
        snprintf(gpath, sizeof(gpath), "/helix/games?name=%s", enc_g);
        https_resp_t gresp;
        if (helix_api_call("GET", gpath, NULL, &gresp) == 0) {
            if (gresp.status == 200 && gresp.body) {
                const char *data = strstr(gresp.body, "\"data\"");
                const char *obj  = data ? strchr(data, '{') : NULL;
                if (obj) jstr(obj, "id", gid, sizeof(gid));
            }
            https_resp_free(&gresp);
        }
        if (gid[0]) slog("[helix] resolved game '%s' -> game_id=%s\n", game_name, gid);
    }

    if (!has_title && !gid[0]) return 0;

    char path[96];
    snprintf(path, sizeof(path), "/helix/channels?broadcaster_id=%s", bid);

    char esc[384], body[512];
    if (has_title && gid[0]) {
        json_escape(title, esc, sizeof(esc));
        snprintf(body, sizeof(body), "{\"title\":\"%s\",\"game_id\":\"%s\"}", esc, gid);
    } else if (has_title) {
        json_escape(title, esc, sizeof(esc));
        snprintf(body, sizeof(body), "{\"title\":\"%s\"}", esc);
    } else {
        snprintf(body, sizeof(body), "{\"game_id\":\"%s\"}", gid);
    }

    https_resp_t resp;
    int rc = helix_api_call("PATCH", path, body, &resp);
    if (rc != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "HTTPS request to api.twitch.tv failed");
        return -1;
    }
    int ok = (resp.status == 204 || resp.status == 200);
    if (!ok) {
        char emsg[128] = "Twitch rejected channel update";
        if (resp.body) jstr(resp.body, "message", emsg, sizeof(emsg));
        slog("[helix] PATCH channel HTTP %d: %s\n", resp.status, emsg);
        if (err_out && err_cap) snprintf(err_out, err_cap, "HTTP %d: %s", resp.status, emsg);
    } else {
        slog("[helix] updated Twitch channel (title=%d game_id=%s)\n",
             has_title ? 1 : 0, gid[0] ? gid : "unchanged");
    }
    https_resp_free(&resp);
    return ok ? 0 : -1;
}

int twitch_helix_set_title(const char *title, char *err_out, size_t err_cap) {
    return twitch_helix_set_channel_info(title, NULL, err_out, err_cap);
}

int twitch_helix_fetch_viewers(void) {
    bng_status_t st;
    broadcast_get_status(&st);
    char bid[32];
    snprintf(bid, sizeof(bid), "%s", st.cfg.keys.twitch_broadcaster_id);
    int has_tok = (st.cfg.keys.twitch_access_token[0] != '\0');
    vault_zero(&st.cfg.keys);

    if (!has_tok || !bid[0]) return -1;

    char path[96];
    snprintf(path, sizeof(path), "/helix/streams?user_id=%s", bid);

    https_resp_t resp;
    if (helix_api_call("GET", path, NULL, &resp) != 0) return -1;
    int vc = 0;
    if (resp.status == 200 && resp.body) {
        jint(resp.body, "viewer_count", &vc);
    } else {
        vc = -1;
    }
    https_resp_free(&resp);
    return vc;
}
