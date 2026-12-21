#include "facebook_api.h"
#include "broadcast.h"
#include "https_client.h"
#include "stream_log.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FB_GRAPH_HOST "graph.facebook.com"
#define FB_API_VER    "/v21.0"

static pthread_mutex_t g_fb_mtx = PTHREAD_MUTEX_INITIALIZER;
static facebook_auth_state_t g_fb_state = { .state = "idle" };
static pthread_t  g_fb_thr;
static int        g_fb_thr_running = 0;
static atomic_int g_fb_cancel = 0;

static char g_fb_last_title[256];
static char g_fb_last_desc[512];
static char g_fb_last_priv[24] = "public";

static const char *fb_privacy_json(const char *priv) {
    if (!priv || !priv[0]) return NULL;
    if (strcmp(priv, "private") == 0 || strcmp(priv, "self") == 0)
        return "{\"value\":\"SELF\"}";
    if (strcmp(priv, "unlisted") == 0 || strcmp(priv, "friends") == 0)
        return "{\"value\":\"ALL_FRIENDS\"}";
    return "{\"value\":\"EVERYONE\"}";
}

static const char *jfind_key(const char *j, const char *key) {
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

static int jget_str(const char *j, const char *key, char *out, size_t cap) {
    const char *p = jfind_key(j, key);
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
            else if (c == '/') c = '/';
            if (n + 1 < cap) out[n++] = c;
        } else {
            if (n + 1 < cap) out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    return 0;
}

static int jget_int(const char *j, const char *key, int *out) {
    const char *p = jfind_key(j, key);
    if (!p) return -1;
    if (*p == '"') p++;
    if (*p != '-' && !isdigit((unsigned char)*p)) return -1;
    *out = (int)strtol(p, NULL, 10);
    return 0;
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
            dst[n++] = hex[c & 0x0F];
        }
    }
    dst[n] = '\0';
}

static void fb_set_state(const char *st, const char *code, const char *uri,
                         const char *page, const char *err) {
    pthread_mutex_lock(&g_fb_mtx);
    snprintf(g_fb_state.state, sizeof(g_fb_state.state), "%s", st ? st : "idle");
    if (code) snprintf(g_fb_state.user_code, sizeof(g_fb_state.user_code), "%s", code);
    if (uri)  snprintf(g_fb_state.verification_uri, sizeof(g_fb_state.verification_uri), "%s", uri);
    if (page) snprintf(g_fb_state.page_name, sizeof(g_fb_state.page_name), "%s", page);
    if (err)  snprintf(g_fb_state.error, sizeof(g_fb_state.error), "%s", err);
    pthread_mutex_unlock(&g_fb_mtx);
}

void facebook_api_get_auth_state(facebook_auth_state_t *out) {
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_fb_mtx);
    *out = g_fb_state;
    pthread_mutex_unlock(&g_fb_mtx);

    if (strcmp(out->state, "pending") != 0 && strcmp(out->state, "error") != 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        if (st.cfg.keys.facebook_access_token[0]) {
            snprintf(out->state, sizeof(out->state), "linked");
            snprintf(out->page_name, sizeof(out->page_name), "%s",
                     st.cfg.keys.facebook_page_name[0] ? st.cfg.keys.facebook_page_name : "Facebook Live");
        }
        vault_zero(&st.cfg.keys);
    }
}

void facebook_api_cancel_auth(void) {
    atomic_store(&g_fb_cancel, 1);
    pthread_mutex_lock(&g_fb_mtx);
    int run = g_fb_thr_running;
    pthread_t thr = g_fb_thr;
    g_fb_thr_running = 0;
    pthread_mutex_unlock(&g_fb_mtx);
    if (run) pthread_join(thr, NULL);
}

void facebook_api_unlink(void) {
    facebook_api_cancel_auth();
    bng_status_t st;
    broadcast_get_status(&st);
    bng_config_t nc = st.cfg;
    vault_zero(&st.cfg.keys);

    nc.keys.facebook_access_token[0] = '\0';
    nc.keys.facebook_target_id[0]    = '\0';
    nc.keys.facebook_page_name[0]    = '\0';
    nc.keys.facebook_video_id[0]     = '\0';
    nc.keys.facebook_key[0]          = '\0';
    nc.enable_facebook               = 0;
    bng_config_recalc_multistream(&nc);
    broadcast_update_config(&nc, 0);
    vault_zero(&nc.keys);

    fb_set_state("idle", "", "", "", "");
    slog("[fb] unlinked Facebook account\n");
}

static int resolve_fb_target(const char *user_token,
                             char *target_id, size_t tid_cap,
                             char *page_name, size_t pn_cap,
                             char *best_token, size_t bt_cap) {
    snprintf(target_id, tid_cap, "me");
    snprintf(page_name, pn_cap, "Facebook Live");
    snprintf(best_token, bt_cap, "%s", user_token);

    char tok_enc[1024];
    url_encode(user_token, tok_enc, sizeof(tok_enc));

    /* 1. Fetch user's name */
    char path[1280];
    snprintf(path, sizeof(path), FB_API_VER "/me?fields=id,name&access_token=%s", tok_enc);
    https_resp_t r = {0};
    if (https_request("GET", FB_GRAPH_HOST, path, NULL, NULL, NULL, &r) == 0) {
        if (r.status == 200 && r.body) {
            char nm[128] = {0};
            if (jget_str(r.body, "name", nm, sizeof(nm)) == 0 && nm[0]) {
                snprintf(page_name, pn_cap, "%s", nm);
            }
        }
        https_resp_free(&r);
    }

    /* 2. Prefer first managed Facebook Page (Pages have full publish_video + persistent Page token) */
    snprintf(path, sizeof(path), FB_API_VER "/me/accounts?fields=id,name,access_token&limit=1&access_token=%s", tok_enc);
    memset(&r, 0, sizeof(r));
    if (https_request("GET", FB_GRAPH_HOST, path, NULL, NULL, NULL, &r) == 0) {
        if (r.status == 200 && r.body) {
            const char *dp = strstr(r.body, "\"data\"");
            if (dp) {
                char pid[64] = {0}, pnm[128] = {0}, ptok[512] = {0};
                if (jget_str(dp, "id", pid, sizeof(pid)) == 0 && pid[0] &&
                    jget_str(dp, "access_token", ptok, sizeof(ptok)) == 0 && ptok[0]) {
                    snprintf(target_id, tid_cap, "%s", pid);
                    snprintf(best_token, bt_cap, "%s", ptok);
                    if (jget_str(dp, "name", pnm, sizeof(pnm)) == 0 && pnm[0]) {
                        snprintf(page_name, pn_cap, "%s", pnm);
                    }
                    slog("[fb] using Facebook Page '%s' (id=%s)\n", page_name, target_id);
                }
            }
        }
        https_resp_free(&r);
    }
    return 0;
}

typedef struct fb_poll_args {
    char app_id[64];
    char client_token[128];
    char code[256];
    int  interval;
    int  expires_in;
} fb_poll_args_t;

static void *fb_poll_thread(void *arg) {
    fb_poll_args_t *pa = (fb_poll_args_t *)arg;
    int elapsed = 0;
    int iv = (pa->interval >= 5) ? pa->interval : 5;

    while (!atomic_load(&g_fb_cancel) && elapsed < pa->expires_in) {
        for (int i = 0; i < iv * 10 && !atomic_load(&g_fb_cancel); i++) usleep(100000);
        if (atomic_load(&g_fb_cancel)) break;
        elapsed += iv;

        char body[1024];
        char at_enc[384], code_enc[512], raw_at[224];
        snprintf(raw_at, sizeof(raw_at), "%s|%s", pa->app_id, pa->client_token);
        url_encode(raw_at, at_enc, sizeof(at_enc));
        url_encode(pa->code, code_enc, sizeof(code_enc));
        snprintf(body, sizeof(body), "access_token=%s&code=%s", at_enc, code_enc);

        https_resp_t r = {0};
        if (https_request("POST", FB_GRAPH_HOST, FB_API_VER "/device/login_status",
                          NULL, "application/x-www-form-urlencoded", body, &r) != 0) {
            continue;
        }

        if (r.status == 200 && r.body) {
            char utok[512] = {0};
            if (jget_str(r.body, "access_token", utok, sizeof(utok)) == 0 && utok[0]) {
                https_resp_free(&r);

                char tid[64] = {0}, pname[128] = {0}, btok[512] = {0};
                resolve_fb_target(utok, tid, sizeof(tid), pname, sizeof(pname), btok, sizeof(btok));
                memset(utok, 0, sizeof(utok));

                bng_status_t st;
                broadcast_get_status(&st);
                bng_config_t nc = st.cfg;
                vault_zero(&st.cfg.keys);

                snprintf(nc.keys.facebook_app_id, sizeof(nc.keys.facebook_app_id), "%s", pa->app_id);
                snprintf(nc.keys.facebook_client_token, sizeof(nc.keys.facebook_client_token), "%s", pa->client_token);
                snprintf(nc.keys.facebook_access_token, sizeof(nc.keys.facebook_access_token), "%s", btok);
                snprintf(nc.keys.facebook_target_id, sizeof(nc.keys.facebook_target_id), "%s", tid);
                snprintf(nc.keys.facebook_page_name, sizeof(nc.keys.facebook_page_name), "%s", pname);
                broadcast_update_config(&nc, 1);
                vault_zero(&nc.keys);
                memset(btok, 0, sizeof(btok));

                fb_set_state("linked", "", "", pname, "");
                slog("[fb] linked Facebook as %s\n", pname);
                dng_notify("Facebook linked: %s", pname);
                free(pa);
                return NULL;
            }
        } else if (r.body) {
            int subcode = 0;
            jget_int(r.body, "error_subcode", &subcode);
            if (subcode == 1349174) {
                /* authorization_pending */
            } else if (subcode == 1349172) {
                /* slow_down */
                iv += 3;
            } else if (subcode == 1349152) {
                https_resp_free(&r);
                fb_set_state("error", "", "", "", "Login code expired — try again");
                free(pa);
                return NULL;
            } else {
                char msg[140] = {0};
                jget_str(r.body, "message", msg, sizeof(msg));
                https_resp_free(&r);
                fb_set_state("error", "", "", "", msg[0] ? msg : "Facebook login declined");
                free(pa);
                return NULL;
            }
        }
        https_resp_free(&r);
    }

    if (!atomic_load(&g_fb_cancel)) {
        fb_set_state("error", "", "", "", "Login timed out — try again");
    }
    free(pa);
    return NULL;
}

int facebook_api_start_device_auth(const char *app_id, const char *client_token,
                                   char *err_out, size_t err_cap) {
    facebook_api_cancel_auth();

    bng_status_t st;
    broadcast_get_status(&st);
    char aid[64] = {0}, ctok[128] = {0};
    if (app_id && app_id[0])               snprintf(aid, sizeof(aid), "%s", app_id);
    else if (st.cfg.keys.facebook_app_id[0]) snprintf(aid, sizeof(aid), "%s", st.cfg.keys.facebook_app_id);
    else                                   snprintf(aid, sizeof(aid), "%s", BNG_DEFAULT_FB_APP_ID);

    if (client_token && client_token[0])           snprintf(ctok, sizeof(ctok), "%s", client_token);
    else if (st.cfg.keys.facebook_client_token[0]) snprintf(ctok, sizeof(ctok), "%s", st.cfg.keys.facebook_client_token);
    else                                           snprintf(ctok, sizeof(ctok), "%s", BNG_DEFAULT_FB_CLIENT_TOKEN);
    vault_zero(&st.cfg.keys);

    if (!aid[0] || !ctok[0]) {
        if (err_out && err_cap)
            snprintf(err_out, err_cap, "Enter Meta App ID & Client Token (or paste a Live Producer stream key)");
        return -1;
    }

    char raw_at[224], at_enc[384], body[640];
    snprintf(raw_at, sizeof(raw_at), "%s|%s", aid, ctok);
    url_encode(raw_at, at_enc, sizeof(at_enc));
    snprintf(body, sizeof(body),
             "access_token=%s&scope=public_profile,publish_video,pages_show_list,pages_read_engagement",
             at_enc);

    https_resp_t r = {0};
    if (https_request("POST", FB_GRAPH_HOST, FB_API_VER "/device/login",
                      NULL, "application/x-www-form-urlencoded", body, &r) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not reach graph.facebook.com");
        return -1;
    }

    if (r.status != 200 || !r.body) {
        char msg[140] = {0};
        if (r.body) jget_str(r.body, "message", msg, sizeof(msg));
        https_resp_free(&r);
        if (err_out && err_cap) snprintf(err_out, err_cap, "%s", msg[0] ? msg : "Facebook device login rejected");
        return -1;
    }

    char code[256] = {0}, ucode[32] = {0}, vuri[256] = {0};
    int interval = 5, expires = 420;
    jget_str(r.body, "code", code, sizeof(code));
    jget_str(r.body, "user_code", ucode, sizeof(ucode));
    jget_str(r.body, "verification_uri", vuri, sizeof(vuri));
    jget_int(r.body, "interval", &interval);
    jget_int(r.body, "expires_in", &expires);
    https_resp_free(&r);

    if (!code[0] || !ucode[0]) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid device login response from Facebook");
        return -1;
    }
    if (!vuri[0]) snprintf(vuri, sizeof(vuri), "https://www.facebook.com/device");

    fb_poll_args_t *pa = calloc(1, sizeof(*pa));
    if (!pa) return -1;
    snprintf(pa->app_id, sizeof(pa->app_id), "%s", aid);
    snprintf(pa->client_token, sizeof(pa->client_token), "%s", ctok);
    snprintf(pa->code, sizeof(pa->code), "%s", code);
    pa->interval   = interval;
    pa->expires_in = expires;

    fb_set_state("pending", ucode, vuri, "", "");
    atomic_store(&g_fb_cancel, 0);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u);
    int pc = pthread_create(&g_fb_thr, &attr, fb_poll_thread, pa);
    pthread_attr_destroy(&attr);
    if (pc != 0) {
        free(pa);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed to start poll thread");
        return -1;
    }
    pthread_mutex_lock(&g_fb_mtx);
    g_fb_thr_running = 1;
    pthread_mutex_unlock(&g_fb_mtx);
    slog("[fb] device login started: %s code=%s\n", vuri, ucode);
    return 0;
}

int facebook_api_prepare_live(const char *title, const char *description, const char *privacy) {
    bng_status_t st;
    broadcast_get_status(&st);
    char tok[512] = {0}, tid[64] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.facebook_access_token);
    snprintf(tid, sizeof(tid), "%s", st.cfg.keys.facebook_target_id[0] ? st.cfg.keys.facebook_target_id : "me");
    vault_zero(&st.cfg.keys);
    if (!tok[0]) return -1;

    pthread_mutex_lock(&g_fb_mtx);
    const char *use_title = (title && title[0]) ? title : (g_fb_last_title[0] ? g_fb_last_title : "PS5 Live Broadcast");
    const char *use_desc  = (description && description[0]) ? description : g_fb_last_desc;
    const char *use_priv  = (privacy && privacy[0]) ? privacy : g_fb_last_priv;
    char tcopy[256], dcopy[512], pcopy[24];
    snprintf(tcopy, sizeof(tcopy), "%s", use_title);
    snprintf(dcopy, sizeof(dcopy), "%s", use_desc);
    snprintf(pcopy, sizeof(pcopy), "%s", use_priv);
    pthread_mutex_unlock(&g_fb_mtx);

    char tok_enc[1024], t_enc[512], d_enc[1024], p_enc[128] = {0};
    url_encode(tok, tok_enc, sizeof(tok_enc));
    url_encode(tcopy, t_enc, sizeof(t_enc));
    url_encode(dcopy, d_enc, sizeof(d_enc));
    const char *pjson = fb_privacy_json(pcopy);
    if (pjson && strcmp(tid, "me") == 0) url_encode(pjson, p_enc, sizeof(p_enc));

    char path[160], body[3200];
    snprintf(path, sizeof(path), FB_API_VER "/%s/live_videos", tid);
    if (p_enc[0]) {
        snprintf(body, sizeof(body), "status=LIVE_NOW&title=%s&description=%s&privacy=%s&access_token=%s",
                 t_enc, d_enc, p_enc, tok_enc);
    } else {
        snprintf(body, sizeof(body), "status=LIVE_NOW&title=%s&description=%s&access_token=%s",
                 t_enc, d_enc, tok_enc);
    }
    memset(tok, 0, sizeof(tok));

    https_resp_t r = {0};
    if (https_request("POST", FB_GRAPH_HOST, path, NULL,
                      "application/x-www-form-urlencoded", body, &r) != 0) {
        slog("[fb] prepare_live transport failed\n");
        return -1;
    }

    int rc = -1;
    if (r.status == 200 && r.body) {
        char vid[64] = {0}, surl[512] = {0};
        jget_str(r.body, "id", vid, sizeof(vid));
        if (jget_str(r.body, "secure_stream_url", surl, sizeof(surl)) != 0 || !surl[0]) {
            jget_str(r.body, "stream_url", surl, sizeof(surl));
        }
        char *slash = strrchr(surl, '/');
        if (slash && slash[1]) {
            *slash = '\0';
            const char *skey = slash + 1;

            bng_status_t cur;
            broadcast_get_status(&cur);
            bng_config_t nc = cur.cfg;
            vault_zero(&cur.cfg.keys);

            snprintf(nc.facebook_url, sizeof(nc.facebook_url), "%s", surl);
            snprintf(nc.keys.facebook_key, sizeof(nc.keys.facebook_key), "%s", skey);
            if (vid[0]) snprintf(nc.keys.facebook_video_id, sizeof(nc.keys.facebook_video_id), "%s", vid);
            broadcast_update_config(&nc, 1);
            vault_zero(&nc.keys);
            slog("[fb] created live_video id=%s url=%s\n", vid, surl);
            rc = 0;
        }
    } else if (r.body) {
        char msg[140] = {0};
        jget_str(r.body, "message", msg, sizeof(msg));
        slog("[fb] prepare_live failed (HTTP %d): %s\n", r.status, msg);
    }
    https_resp_free(&r);
    return rc;
}

int facebook_api_set_meta(const char *title, const char *description, const char *privacy,
                          char *err_out, size_t err_cap) {
    pthread_mutex_lock(&g_fb_mtx);
    if (title && title[0])     snprintf(g_fb_last_title, sizeof(g_fb_last_title), "%s", title);
    if (description)           snprintf(g_fb_last_desc, sizeof(g_fb_last_desc), "%s", description);
    if (privacy && privacy[0]) snprintf(g_fb_last_priv, sizeof(g_fb_last_priv), "%s", privacy);
    pthread_mutex_unlock(&g_fb_mtx);

    bng_status_t st;
    broadcast_get_status(&st);
    char tok[512] = {0}, vid[64] = {0}, tid[64] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.facebook_access_token);
    snprintf(vid, sizeof(vid), "%s", st.cfg.keys.facebook_video_id);
    snprintf(tid, sizeof(tid), "%s", st.cfg.keys.facebook_target_id[0] ? st.cfg.keys.facebook_target_id : "me");
    vault_zero(&st.cfg.keys);

    if (!tok[0]) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Facebook not linked");
        return -1;
    }
    if (!vid[0]) return 0; /* Will be applied when next live_video is created */

    char tok_enc[1024], t_enc[512], d_enc[1024], p_enc[128] = {0};
    url_encode(tok, tok_enc, sizeof(tok_enc));
    url_encode(title ? title : "", t_enc, sizeof(t_enc));
    url_encode(description ? description : "", d_enc, sizeof(d_enc));
    const char *pjson = fb_privacy_json(privacy);
    if (pjson && strcmp(tid, "me") == 0) url_encode(pjson, p_enc, sizeof(p_enc));
    memset(tok, 0, sizeof(tok));

    char path[160], body[3200];
    snprintf(path, sizeof(path), FB_API_VER "/%s", vid);
    if (p_enc[0]) {
        snprintf(body, sizeof(body), "title=%s&description=%s&privacy=%s&access_token=%s",
                 t_enc, d_enc, p_enc, tok_enc);
    } else {
        snprintf(body, sizeof(body), "title=%s&description=%s&access_token=%s",
                 t_enc, d_enc, tok_enc);
    }

    https_resp_t r = {0};
    if (https_request("POST", FB_GRAPH_HOST, path, NULL,
                      "application/x-www-form-urlencoded", body, &r) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Network error updating Facebook title");
        return -1;
    }
    int ok = (r.status == 200);
    if (!ok && r.body && err_out && err_cap) {
        jget_str(r.body, "message", err_out, err_cap);
    }
    https_resp_free(&r);
    return ok ? 0 : -1;
}

void facebook_api_end_live(void) {
    bng_status_t st;
    broadcast_get_status(&st);
    char tok[512] = {0}, vid[64] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.facebook_access_token);
    snprintf(vid, sizeof(vid), "%s", st.cfg.keys.facebook_video_id);
    vault_zero(&st.cfg.keys);
    if (!tok[0] || !vid[0]) return;

    char tok_enc[1024], path[160], body[1280];
    url_encode(tok, tok_enc, sizeof(tok_enc));
    memset(tok, 0, sizeof(tok));
    snprintf(path, sizeof(path), FB_API_VER "/%s", vid);
    snprintf(body, sizeof(body), "end_live_video=true&access_token=%s", tok_enc);

    https_resp_t r = {0};
    if (https_request("POST", FB_GRAPH_HOST, path, NULL,
                      "application/x-www-form-urlencoded", body, &r) == 0) {
        https_resp_free(&r);
    }
}

int facebook_api_fetch_viewers(void) {
    bng_status_t st;
    broadcast_get_status(&st);
    char tok[512] = {0}, vid[64] = {0};
    snprintf(tok, sizeof(tok), "%s", st.cfg.keys.facebook_access_token);
    snprintf(vid, sizeof(vid), "%s", st.cfg.keys.facebook_video_id);
    vault_zero(&st.cfg.keys);
    if (!tok[0] || !vid[0]) return -1;

    char tok_enc[1024], path[1400];
    url_encode(tok, tok_enc, sizeof(tok_enc));
    memset(tok, 0, sizeof(tok));
    snprintf(path, sizeof(path), FB_API_VER "/%s?fields=live_views&access_token=%s", vid, tok_enc);

    https_resp_t r = {0};
    if (https_request("GET", FB_GRAPH_HOST, path, NULL, NULL, NULL, &r) != 0) return -1;
    int vc = -1;
    if (r.status == 200 && r.body) {
        jget_int(r.body, "live_views", &vc);
    }
    https_resp_free(&r);
    return vc;
}
