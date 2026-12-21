#include "broadcast.h"
#include "chat_client.h"
#include "facebook_api.h"
#include "rtmp_pub.h"
#include "stream_avcap.h"
#include "stream_log.h"
#include "twitch_helix.h"
#include "youtube_api.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TARGET_Q_SLOTS 96

static const char *TARGET_IDS[BNG_MAX_TARGETS] = {
    "twitch", "youtube", "facebook", "tiktok", "kick", "custom0", "custom1", "custom2", "custom3"
};

typedef struct pkt_item {
    uint8_t *data;
    size_t   len;
    uint32_t ts_ms;
    uint8_t  is_video;
    uint8_t  is_key;
} pkt_item_t;

typedef struct target_ctx {
    int            idx;
    int            active;
    char           name[48];
    char           url[512];
    char           key[256];
    uint32_t       width;
    uint32_t       height;
    uint32_t       fps;
    uint32_t       video_kbps;
    uint32_t       audio_kbps;
    uint32_t       audio_codec;
    uint32_t       auto_reconnect;

    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    pkt_item_t      q[TARGET_Q_SLOTS];
    size_t          q_head;
    size_t          q_tail;
    size_t          q_count;
    int             q_closed;

    atomic_int          state;
    atomic_uint_fast64_t bytes_sent;
    atomic_uint_fast64_t dropped;
    char                last_error[128];

    pthread_t       thr;
    int             thr_started;
} target_ctx_t;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static bng_config_t    g_cfg;
static bng_state_t     g_state = BNG_STATE_OFFLINE;
static char            g_last_err[192];

static uint64_t             g_live_t0_ms   = 0;
static atomic_uint_fast64_t g_video_frames = 0;
static atomic_uint_fast64_t g_audio_frames = 0;
static atomic_uint_fast64_t g_bytes_sent   = 0;
static atomic_uint          g_cur_fps      = 0;
static atomic_uint          g_cur_kbps     = 0;
static atomic_int           g_audio_active = 0;
static atomic_int           g_viewer_count = 0;

static target_ctx_t g_targets[BNG_MAX_TARGETS];
static int          g_targets_inited = 0;

static pthread_t  g_worker_thr;
static int        g_worker_running = 0;
static atomic_int g_stop_req = 0;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

const char *bng_state_name(bng_state_t s) {
    switch (s) {
        case BNG_STATE_OFFLINE:      return "OFFLINE";
        case BNG_STATE_CONNECTING:   return "CONNECTING";
        case BNG_STATE_LIVE:         return "LIVE";
        case BNG_STATE_RECONNECTING: return "RECONNECTING";
        case BNG_STATE_ERROR:        return "ERROR";
        default:                     return "UNKNOWN";
    }
}

static void set_state(bng_state_t st, const char *err) {
    pthread_mutex_lock(&g_mtx);
    g_state = st;
    if (err) snprintf(g_last_err, sizeof(g_last_err), "%s", err);
    else if (st == BNG_STATE_LIVE || st == BNG_STATE_OFFLINE) g_last_err[0] = '\0';
    pthread_mutex_unlock(&g_mtx);
}

static void target_set_err(target_ctx_t *t, const char *err) {
    pthread_mutex_lock(&t->mtx);
    snprintf(t->last_error, sizeof(t->last_error), "%s", err ? err : "");
    pthread_mutex_unlock(&t->mtx);
}

static void target_q_clear_locked(target_ctx_t *t) {
    while (t->q_count > 0) {
        free(t->q[t->q_head].data);
        t->q[t->q_head].data = NULL;
        t->q_head = (t->q_head + 1) % TARGET_Q_SLOTS;
        t->q_count--;
    }
}

static void target_push(target_ctx_t *t, int is_video, int is_key,
                        uint32_t ts_ms, const uint8_t *data, size_t len) {
    if (!t->active || !data || len == 0) return;
    int st = atomic_load(&t->state);
    if (st != BNG_STATE_LIVE) return;

    pthread_mutex_lock(&t->mtx);
    if (t->q_closed) {
        pthread_mutex_unlock(&t->mtx);
        return;
    }
    if (t->q_count >= TARGET_Q_SLOTS) {
        if (is_video && !is_key) {
            atomic_fetch_add(&t->dropped, 1);
            pthread_mutex_unlock(&t->mtx);
            return;
        }
        /* Flush stale queue on keyframe/audio when congested */
        atomic_fetch_add(&t->dropped, (uint64_t)t->q_count);
        target_q_clear_locked(t);
    }

    uint8_t *copy = malloc(len);
    if (!copy) {
        atomic_fetch_add(&t->dropped, 1);
        pthread_mutex_unlock(&t->mtx);
        return;
    }
    memcpy(copy, data, len);

    pkt_item_t *slot = &t->q[t->q_tail];
    slot->data     = copy;
    slot->len      = len;
    slot->ts_ms    = ts_ms;
    slot->is_video = (uint8_t)is_video;
    slot->is_key   = (uint8_t)is_key;
    t->q_tail = (t->q_tail + 1) % TARGET_Q_SLOTS;
    t->q_count++;
    pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&t->mtx);
}

static void *target_sender_thread(void *arg) {
    target_ctx_t *t = (target_ctx_t *)arg;
    int first = 1;

    while (!atomic_load(&g_stop_req)) {
        pthread_mutex_lock(&t->mtx);
        int closed = t->q_closed;
        target_q_clear_locked(t);
        pthread_mutex_unlock(&t->mtx);
        if (closed) break;

        atomic_store(&t->state, first ? BNG_STATE_CONNECTING : BNG_STATE_RECONNECTING);

        rtmp_pub_cfg_t rcfg = {
            .url         = t->url,
            .stream_key  = t->key,
            .width       = t->width,
            .height      = t->height,
            .fps         = t->fps,
            .video_kbps  = t->video_kbps,
            .audio_kbps  = t->audio_kbps,
            .audio_codec = (t->audio_codec == AVCAP_CODEC_OPUS) ? RTMP_AUDIO_OPUS : RTMP_AUDIO_AAC,
        };
        char err[128] = {0};
        rtmp_pub_t *pub = rtmp_pub_open(&rcfg, err, sizeof(err));
        if (!pub) {
            slog("[bng:%s] RTMP open failed: %s\n", TARGET_IDS[t->idx], err);
            target_set_err(t, err[0] ? err : "connection failed");
            atomic_store(&t->state, BNG_STATE_ERROR);
            if (!t->auto_reconnect || first) break;
            for (int i = 0; i < 30 && !atomic_load(&g_stop_req); i++) {
                pthread_mutex_lock(&t->mtx);
                closed = t->q_closed;
                pthread_mutex_unlock(&t->mtx);
                if (closed) break;
                usleep(100000);
            }
            continue;
        }

        first = 0;
        target_set_err(t, "");
        atomic_store(&t->state, BNG_STATE_LIVE);
        slog("[bng:%s] LIVE\n", TARGET_IDS[t->idx]);

        uint64_t prev_sent = atomic_load(&t->bytes_sent);
        int conn_err = 0;

        while (!atomic_load(&g_stop_req) && !conn_err) {
            pkt_item_t item = {0};
            int have = 0;

            pthread_mutex_lock(&t->mtx);
            while (t->q_count == 0 && !t->q_closed && !atomic_load(&g_stop_req)) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 100000000L;
                if (ts.tv_nsec >= 1000000000L) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000L;
                }
                pthread_cond_timedwait(&t->cv, &t->mtx, &ts);
            }
            if (t->q_count > 0) {
                item = t->q[t->q_head];
                t->q[t->q_head].data = NULL;
                t->q_head = (t->q_head + 1) % TARGET_Q_SLOTS;
                t->q_count--;
                have = 1;
            }
            closed = t->q_closed;
            pthread_mutex_unlock(&t->mtx);

            if (closed || atomic_load(&g_stop_req)) {
                free(item.data);
                break;
            }
            if (!have) {
                if (rtmp_pub_poll_rx(pub) < 0) {
                    conn_err = 1;
                    snprintf(err, sizeof(err), "Ingest server closed connection");
                }
                continue;
            }

            int rc;
            if (item.is_video) {
                rc = rtmp_pub_send_video_annexb(pub, item.data, item.len, item.is_key, item.ts_ms);
            } else if (t->audio_codec == AVCAP_CODEC_OPUS) {
                rc = rtmp_pub_send_audio_opus(pub, item.data, item.len, item.ts_ms);
            } else {
                rc = rtmp_pub_send_audio_aac(pub, item.data, item.len, item.ts_ms);
            }
            free(item.data);

            if (rc < 0) {
                conn_err = 1;
                snprintf(err, sizeof(err), "Connection lost while sending");
                break;
            }
            if (rtmp_pub_poll_rx(pub) < 0) {
                conn_err = 1;
                snprintf(err, sizeof(err), "Ingest server closed connection");
                break;
            }
            atomic_store(&t->bytes_sent, prev_sent + rtmp_pub_bytes_sent(pub));
        }

        rtmp_pub_close(pub);

        pthread_mutex_lock(&t->mtx);
        closed = t->q_closed;
        target_q_clear_locked(t);
        pthread_mutex_unlock(&t->mtx);

        if (closed || atomic_load(&g_stop_req)) {
            atomic_store(&t->state, BNG_STATE_OFFLINE);
            break;
        }
        if (conn_err) {
            target_set_err(t, err[0] ? err : "disconnected");
            if (!t->auto_reconnect) {
                atomic_store(&t->state, BNG_STATE_ERROR);
                break;
            }
            atomic_store(&t->state, BNG_STATE_RECONNECTING);
            slog("[bng:%s] reconnecting in 3s (%s)\n", TARGET_IDS[t->idx], err);
            for (int i = 0; i < 30 && !atomic_load(&g_stop_req); i++) {
                pthread_mutex_lock(&t->mtx);
                closed = t->q_closed;
                pthread_mutex_unlock(&t->mtx);
                if (closed) break;
                usleep(100000);
            }
        }
    }

    if (atomic_load(&g_stop_req)) atomic_store(&t->state, BNG_STATE_OFFLINE);
    memset(t->key, 0, sizeof(t->key));
    return NULL;
}

typedef struct audio_ctx {
    stream_avcap_t *cap;
    uint32_t        audio_codec;
    atomic_int     *session_stop;
} audio_ctx_t;

static void *audio_pump_thread(void *arg) {
    audio_ctx_t *a = (audio_ctx_t *)arg;
    uint8_t pkt[4096];
    uint64_t retry_ms = 0;
    uint64_t a_idx = 0;
    const uint64_t samples_per_pkt = (a->audio_codec == AVCAP_CODEC_OPUS) ? 960ULL : 1024ULL;

    while (!atomic_load(&g_stop_req) && !atomic_load(a->session_stop)) {
        if (!stream_avcap_ensure_audio(a->cap)) {
            atomic_store(&g_audio_active, 0);
            uint64_t now = mono_ms();
            if (now - retry_ms > 5000) {
                retry_ms = now;
                slog("[bng] waiting for game audio...\n");
            }
            usleep(250000);
            continue;
        }
        atomic_store(&g_audio_active, 1);

        int n = (a->audio_codec == AVCAP_CODEC_OPUS)
                ? stream_avcap_read_audio_opus(a->cap, pkt, sizeof(pkt))
                : stream_avcap_read_audio_aac(a->cap, pkt, sizeof(pkt));
        if (n < 0) {
            slog("[bng] ReadAudio error: %#x (retrying)\n", n);
            atomic_store(&g_audio_active, 0);
            usleep(200000);
            continue;
        }
        if (n == 0) continue;

        uint32_t ts = (uint32_t)((a_idx * samples_per_pkt * 1000ULL) / 48000ULL);
        a_idx++;
        for (int i = 0; i < BNG_MAX_TARGETS; i++) {
            if (g_targets[i].active) {
                target_push(&g_targets[i], 0, 0, ts, pkt, (size_t)n);
            }
        }
        atomic_fetch_add(&g_audio_frames, 1);
    }

    atomic_store(&g_audio_active, 0);
    return NULL;
}

static void *viewer_poll_thread(void *arg) {
    atomic_int *session_stop = (atomic_int *)arg;
    atomic_store(&g_viewer_count, 0);
    /* Wait 8s after stream start before first viewer poll, then every 15s (YouTube every 60s for quota) */
    for (int i = 0; i < 80 && !atomic_load(&g_stop_req) && !atomic_load(session_stop); i++)
        usleep(100000);
    int tick = 0;
    int last_tw = 0, last_yt = 0, last_fb = 0;
    while (!atomic_load(&g_stop_req) && !atomic_load(session_stop)) {
        int total = 0, any = 0;
        if (g_targets[0].active) {
            int vc = twitch_helix_fetch_viewers();
            if (vc >= 0) { last_tw = vc; any = 1; }
            total += last_tw;
        }
        if (g_targets[1].active) {
            if ((tick % 4) == 0) {
                int vc = youtube_api_fetch_viewers();
                if (vc >= 0) { last_yt = vc; any = 1; }
            } else if (last_yt > 0) {
                any = 1;
            }
            total += last_yt;
        }
        if (g_targets[2].active) {
            if ((tick % 4) == 0) {
                int vc = facebook_api_fetch_viewers();
                if (vc >= 0) { last_fb = vc; any = 1; }
            } else if (last_fb > 0) {
                any = 1;
            }
            total += last_fb;
        }
        if (any) atomic_store(&g_viewer_count, total);
        tick++;
        for (int i = 0; i < 150 && !atomic_load(&g_stop_req) && !atomic_load(session_stop); i++)
            usleep(100000);
    }
    atomic_store(&g_viewer_count, 0);
    return NULL;
}

static int prepare_targets(const bng_config_t *cfg, uint32_t acodec) {
    int count = 0;
    const char *urls[BNG_MAX_TARGETS]  = {0};
    const char *keys[BNG_MAX_TARGETS]  = {0};
    const char *names[BNG_MAX_TARGETS] = { "Twitch", "YouTube", "Facebook Live", "TikTok Live", "Kick", "Custom RTMP", "Custom RTMP 2", "Custom RTMP 3", "Custom RTMP 4" };
    int want[BNG_MAX_TARGETS] = {0};

    urls[0] = cfg->twitch_url;
    keys[0] = cfg->keys.twitch_key;
    urls[1] = cfg->youtube_url;
    keys[1] = cfg->keys.youtube_key;
    urls[2] = cfg->facebook_url;
    keys[2] = cfg->keys.facebook_key;
    urls[3] = cfg->tiktok_url;
    keys[3] = cfg->keys.tiktok_key;
    urls[4] = cfg->kick_url;
    keys[4] = cfg->keys.kick_key;
    for (uint32_t ci = 0; ci < cfg->custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
        urls[5 + ci] = cfg->custom_dests[ci].url;
        keys[5 + ci] = cfg->keys.custom_keys[ci];
        if (cfg->custom_dests[ci].name[0]) names[5 + ci] = cfg->custom_dests[ci].name;
    }

    if (cfg->multistream) {
        want[0] = cfg->enable_twitch   && urls[0][0] && keys[0][0];
        want[1] = cfg->enable_youtube  && urls[1][0] && keys[1][0];
        want[2] = cfg->enable_facebook && urls[2][0] && keys[2][0];
        want[3] = cfg->enable_tiktok   && urls[3][0] && keys[3][0];
        want[4] = cfg->enable_kick     && urls[4][0] && keys[4][0];
        for (uint32_t ci = 0; ci < cfg->custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
            want[5 + ci] = cfg->custom_dests[ci].enabled && urls[5 + ci][0] && keys[5 + ci][0];
        }
    } else if (strcmp(cfg->preset, "twitch") == 0) {
        want[0] = urls[0][0] && keys[0][0];
    } else if (strcmp(cfg->preset, "youtube") == 0) {
        want[1] = urls[1][0] && keys[1][0];
    } else if (strcmp(cfg->preset, "facebook") == 0) {
        want[2] = urls[2][0] && keys[2][0];
    } else if (strcmp(cfg->preset, "tiktok") == 0) {
        want[3] = urls[3][0] && keys[3][0];
    } else if (strcmp(cfg->preset, "kick") == 0) {
        want[4] = urls[4][0] && keys[4][0];
    } else {
        int any_en = 0;
        for (uint32_t ci = 0; ci < cfg->custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
            if (cfg->custom_dests[ci].enabled && urls[5 + ci][0] && keys[5 + ci][0]) {
                want[5 + ci] = 1;
                any_en = 1;
            }
        }
        if (!any_en && cfg->custom_count > 0 && urls[5][0] && keys[5][0]) {
            want[5] = 1;
        }
    }

    for (int i = 0; i < BNG_MAX_TARGETS; i++) {
        target_ctx_t *t = &g_targets[i];
        pthread_mutex_lock(&t->mtx);
        target_q_clear_locked(t);
        t->q_closed = 0;
        t->last_error[0] = '\0';
        pthread_mutex_unlock(&t->mtx);

        t->idx            = i;
        t->active         = want[i];
        snprintf(t->name, sizeof(t->name), "%s", names[i]);
        t->thr_started    = 0;
        t->width          = cfg->width;
        t->height         = cfg->height;
        t->fps            = cfg->fps;
        t->video_kbps     = cfg->video_kbps;
        t->audio_kbps     = cfg->audio_kbps;
        t->audio_codec    = acodec;
        t->auto_reconnect = cfg->auto_reconnect;
        atomic_store(&t->state, BNG_STATE_OFFLINE);
        atomic_store(&t->bytes_sent, 0);
        atomic_store(&t->dropped, 0);

        if (want[i]) {
            snprintf(t->url, sizeof(t->url), "%s", urls[i]);
            snprintf(t->key, sizeof(t->key), "%s", keys[i]);
            count++;
        } else {
            t->url[0] = '\0';
            t->key[0] = '\0';
        }
    }
    return count;
}

static void stop_all_targets(void) {
    for (int i = 0; i < BNG_MAX_TARGETS; i++) {
        target_ctx_t *t = &g_targets[i];
        pthread_mutex_lock(&t->mtx);
        t->q_closed = 1;
        pthread_cond_broadcast(&t->cv);
        pthread_mutex_unlock(&t->mtx);
    }
    for (int i = 0; i < BNG_MAX_TARGETS; i++) {
        if (g_targets[i].thr_started) {
            pthread_join(g_targets[i].thr, NULL);
            g_targets[i].thr_started = 0;
        }
        g_targets[i].active = 0;
    }
}

static void *broadcast_worker(void *arg) {
    (void)arg;

    bng_config_t cfg;
    pthread_mutex_lock(&g_mtx);
    cfg = g_cfg;
    pthread_mutex_unlock(&g_mtx);

    const uint32_t acodec = cfg.audio_codec ? AVCAP_CODEC_OPUS : AVCAP_CODEC_AAC;
    const size_t vbuf_cap = (cfg.height >= 1440) ? (3u * 1024u * 1024u) : (1600u * 1024u);
    uint8_t *vbuf = malloc(vbuf_cap);
    if (!vbuf) {
        vault_zero(&cfg.keys);
        set_state(BNG_STATE_ERROR, "Out of memory allocating video buffer");
        return NULL;
    }

    set_state(BNG_STATE_CONNECTING, NULL);

    int ntargets = prepare_targets(&cfg, acodec);
    vault_zero(&cfg.keys);
    if (ntargets <= 0) {
        free(vbuf);
        set_state(BNG_STATE_ERROR, "No configured destination enabled");
        return NULL;
    }

    /* 1. Open hardware H.264 + AAC/Opus capture once */
    stream_avcap_cfg_t acfg = {
        .width       = cfg.width,
        .height      = cfg.height,
        .fps         = cfg.fps,
        .bitrate     = cfg.video_kbps * 1000u,
        .audio_bps   = cfg.audio_kbps * 1000u,
        .audio_codec = acodec,
        .full_screen = cfg.full_screen,
        .include_mic = cfg.include_mic,
    };
    stream_avcap_t *cap = stream_avcap_open(&acfg);
    if (!cap) {
        free(vbuf);
        set_state(BNG_STATE_ERROR, "Failed to open PS5 capture (is another capture/Remote Play active?)");
        return NULL;
    }

    /* 2. Spawn per-destination sender threads */
    for (int i = 0; i < BNG_MAX_TARGETS; i++) {
        if (g_targets[i].active) {
            if (pthread_create(&g_targets[i].thr, NULL, target_sender_thread, &g_targets[i]) == 0) {
                g_targets[i].thr_started = 1;
            } else {
                g_targets[i].active = 0;
                atomic_store(&g_targets[i].state, BNG_STATE_ERROR);
                target_set_err(&g_targets[i], "thread spawn failed");
            }
        }
    }

    uint64_t t0_ms = mono_ms();
    pthread_mutex_lock(&g_mtx);
    g_live_t0_ms = t0_ms;
    pthread_mutex_unlock(&g_mtx);
    atomic_store(&g_video_frames, 0);
    atomic_store(&g_audio_frames, 0);
    atomic_store(&g_bytes_sent, 0);
    atomic_store(&g_cur_fps, 0);
    atomic_store(&g_cur_kbps, 0);

    atomic_int session_stop = 0;
    audio_ctx_t actx = {
        .cap          = cap,
        .audio_codec  = acodec,
        .session_stop = &session_stop,
    };
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u);
    pthread_t athr, vthr;
    int athr_ok = (pthread_create(&athr, &attr, audio_pump_thread, &actx) == 0);
    int vthr_ok = (pthread_create(&vthr, &attr, viewer_poll_thread, &session_stop) == 0);
    pthread_attr_destroy(&attr);

    stream_avcap_request_keyframe(cap);

    uint64_t stat_t0     = t0_ms;
    uint64_t stat_frames = 0;
    uint64_t stat_bytes  = 0;
    uint32_t kf_counter  = 0;
    const uint32_t kf_interval = cfg.fps * 2u; /* 2-second GOP */
    uint32_t last_v_ts = 0;
    int      have_v_ts = 0;
    int      notified_live = 0;

    while (!atomic_load(&g_stop_req)) {
        /* Aggregate per-target states */
        int n_live = 0, n_conn = 0, n_err = 0;
        uint64_t total_bytes = 0;
        char first_err[128] = {0};
        for (int i = 0; i < BNG_MAX_TARGETS; i++) {
            if (!g_targets[i].active) continue;
            int st = atomic_load(&g_targets[i].state);
            total_bytes += atomic_load(&g_targets[i].bytes_sent);
            if (st == BNG_STATE_LIVE) n_live++;
            else if (st == BNG_STATE_CONNECTING || st == BNG_STATE_RECONNECTING) n_conn++;
            else if (st == BNG_STATE_ERROR) {
                n_err++;
                if (!first_err[0]) {
                    pthread_mutex_lock(&g_targets[i].mtx);
                    snprintf(first_err, sizeof(first_err), "%s: %s",
                             g_targets[i].name[0] ? g_targets[i].name : TARGET_IDS[i],
                             g_targets[i].last_error);
                    pthread_mutex_unlock(&g_targets[i].mtx);
                }
            }
        }
        atomic_store(&g_bytes_sent, total_bytes);

        if (n_live > 0) {
            if (!notified_live) {
                notified_live = 1;
                chat_client_clear();
                chat_client_start(g_targets[0].active, g_targets[1].active, g_targets[2].active);
                if (ntargets > 1)
                    dng_notify("Multistream LIVE (%d targets, %up%u)", ntargets, cfg.height, cfg.fps);
                else
                    dng_notify("Broadcast LIVE (%up%u, %s)", cfg.height, cfg.fps,
                               acodec == AVCAP_CODEC_OPUS ? "Opus" : "AAC");
            }
            set_state(BNG_STATE_LIVE, NULL);
        } else if (n_conn > 0) {
            set_state(notified_live ? BNG_STATE_RECONNECTING : BNG_STATE_CONNECTING, NULL);
        } else if (n_err > 0) {
            set_state(BNG_STATE_ERROR, first_err[0] ? first_err : "All destinations failed");
            dng_notify("Broadcast failed: %s", first_err[0] ? first_err : "connection error");
            break;
        }

        int is_key = 0;
        uint64_t pts_us = 0;
        int n = stream_avcap_read_video(cap, vbuf, vbuf_cap, &is_key, &pts_us);
        if (n < 0) {
            slog("[bng] ReadVideo ended: %#x\n", n);
            char em[128];
            snprintf(em, sizeof(em), "Video capture interrupted (%#x)", n);
            set_state(BNG_STATE_ERROR, em);
            break;
        }
        if (n == 0) continue; /* privacy-guard skipped frame */

        if (++kf_counter >= kf_interval) {
            kf_counter = 0;
            stream_avcap_request_keyframe(cap);
        }

        uint64_t now = mono_ms();
        uint32_t ts = (uint32_t)(now - t0_ms);
        if (have_v_ts && ts <= last_v_ts) ts = last_v_ts + 1;
        last_v_ts = ts;
        have_v_ts = 1;

        for (int i = 0; i < BNG_MAX_TARGETS; i++) {
            if (g_targets[i].active) {
                target_push(&g_targets[i], 1, is_key, ts, vbuf, (size_t)n);
            }
        }

        atomic_fetch_add(&g_video_frames, 1);
        stat_frames++;

        if (now - stat_t0 >= 1000) {
            uint64_t dt = now - stat_t0;
            uint32_t fps = (uint32_t)((stat_frames * 1000ULL) / dt);
            uint32_t kbps = (uint32_t)(((total_bytes - stat_bytes) * 8ULL) / dt);
            atomic_store(&g_cur_fps, fps);
            atomic_store(&g_cur_kbps, kbps);
            stat_t0 = now;
            stat_frames = 0;
            stat_bytes = total_bytes;
        }
    }

    atomic_store(&session_stop, 1);
    chat_client_stop();
    if (athr_ok) pthread_join(athr, NULL);
    if (vthr_ok) pthread_join(vthr, NULL);
    stop_all_targets();
    stream_avcap_close(cap);
    free(vbuf);

    atomic_store(&g_cur_fps, 0);
    atomic_store(&g_cur_kbps, 0);

    if (atomic_load(&g_stop_req)) {
        set_state(BNG_STATE_OFFLINE, NULL);
        dng_notify("Broadcast stopped");
    }
    return NULL;
}

int broadcast_init(void) {
    pthread_mutex_lock(&g_mtx);
    if (!g_targets_inited) {
        for (int i = 0; i < BNG_MAX_TARGETS; i++) {
            memset(&g_targets[i], 0, sizeof(g_targets[i]));
            g_targets[i].idx = i;
            pthread_mutex_init(&g_targets[i].mtx, NULL);
            pthread_cond_init(&g_targets[i].cv, NULL);
            atomic_store(&g_targets[i].state, BNG_STATE_OFFLINE);
        }
        g_targets_inited = 1;
    }
    bng_config_load(&g_cfg);
    g_state = BNG_STATE_OFFLINE;
    g_last_err[0] = '\0';
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

void broadcast_shutdown(void) {
    twitch_helix_cancel_auth();
    youtube_api_cancel_auth();
    facebook_api_cancel_auth();
    chat_client_stop();
    broadcast_stop();
}

void broadcast_get_status(bng_status_t *out) {
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_mtx);
    out->state = g_state;
    out->cfg = g_cfg;
    snprintf(out->last_error, sizeof(out->last_error), "%s", g_last_err);
    uint64_t t0 = g_live_t0_ms;
    pthread_mutex_unlock(&g_mtx);

    if (out->state == BNG_STATE_LIVE && t0 > 0) {
        out->uptime_sec = (mono_ms() - t0) / 1000ULL;
    }
    out->video_frames = atomic_load(&g_video_frames);
    out->audio_frames = atomic_load(&g_audio_frames);
    out->bytes_sent   = atomic_load(&g_bytes_sent);
    out->cur_fps      = atomic_load(&g_cur_fps);
    out->cur_kbps     = atomic_load(&g_cur_kbps);
    out->audio_active = atomic_load(&g_audio_active);
    out->viewer_count = atomic_load(&g_viewer_count);

    uint32_t tcnt = 5u + out->cfg.custom_count;
    if (tcnt > BNG_MAX_TARGETS) tcnt = BNG_MAX_TARGETS;
    out->target_count = tcnt;
    for (uint32_t i = 0; i < tcnt; i++) {
        out->targets[i].id = TARGET_IDS[i];
        if (i == 0)      snprintf(out->targets[i].name, sizeof(out->targets[i].name), "Twitch");
        else if (i == 1) snprintf(out->targets[i].name, sizeof(out->targets[i].name), "YouTube");
        else if (i == 2) snprintf(out->targets[i].name, sizeof(out->targets[i].name), "Facebook Live");
        else if (i == 3) snprintf(out->targets[i].name, sizeof(out->targets[i].name), "TikTok Live");
        else if (i == 4) snprintf(out->targets[i].name, sizeof(out->targets[i].name), "Kick");
        else             snprintf(out->targets[i].name, sizeof(out->targets[i].name), "%s",
                                  out->cfg.custom_dests[i - 5].name[0] ? out->cfg.custom_dests[i - 5].name : "Custom RTMP");
        out->targets[i].state      = (bng_state_t)atomic_load(&g_targets[i].state);
        out->targets[i].bytes_sent = atomic_load(&g_targets[i].bytes_sent);
        out->targets[i].dropped    = atomic_load(&g_targets[i].dropped);
        pthread_mutex_lock(&g_targets[i].mtx);
        snprintf(out->targets[i].last_error, sizeof(out->targets[i].last_error),
                 "%s", g_targets[i].last_error);
        pthread_mutex_unlock(&g_targets[i].mtx);
    }
}

int broadcast_update_config(const bng_config_t *new_cfg, int preserve_empty_key) {
    pthread_mutex_lock(&g_mtx);
    bng_vault_keys_t old_keys = g_cfg.keys;
    g_cfg = *new_cfg;
    if (preserve_empty_key) {
        if (!g_cfg.keys.twitch_key[0])
            snprintf(g_cfg.keys.twitch_key, sizeof(g_cfg.keys.twitch_key), "%s", old_keys.twitch_key);
        if (!g_cfg.keys.youtube_key[0])
            snprintf(g_cfg.keys.youtube_key, sizeof(g_cfg.keys.youtube_key), "%s", old_keys.youtube_key);
        if (!g_cfg.keys.custom_key[0])
            snprintf(g_cfg.keys.custom_key, sizeof(g_cfg.keys.custom_key), "%s", old_keys.custom_key);
        for (int i = 0; i < BNG_MAX_CUSTOM_DESTS; i++) {
            if (!g_cfg.keys.custom_keys[i][0])
                snprintf(g_cfg.keys.custom_keys[i], sizeof(g_cfg.keys.custom_keys[i]), "%s", old_keys.custom_keys[i]);
        }
        if (!g_cfg.keys.twitch_client_id[0])
            snprintf(g_cfg.keys.twitch_client_id, sizeof(g_cfg.keys.twitch_client_id), "%s", old_keys.twitch_client_id);
        if (!g_cfg.keys.twitch_access_token[0])
            snprintf(g_cfg.keys.twitch_access_token, sizeof(g_cfg.keys.twitch_access_token), "%s", old_keys.twitch_access_token);
        if (!g_cfg.keys.twitch_refresh_token[0])
            snprintf(g_cfg.keys.twitch_refresh_token, sizeof(g_cfg.keys.twitch_refresh_token), "%s", old_keys.twitch_refresh_token);
        if (!g_cfg.keys.twitch_broadcaster_id[0])
            snprintf(g_cfg.keys.twitch_broadcaster_id, sizeof(g_cfg.keys.twitch_broadcaster_id), "%s", old_keys.twitch_broadcaster_id);
        if (!g_cfg.keys.twitch_login[0])
            snprintf(g_cfg.keys.twitch_login, sizeof(g_cfg.keys.twitch_login), "%s", old_keys.twitch_login);
        if (!g_cfg.keys.youtube_client_id[0])
            snprintf(g_cfg.keys.youtube_client_id, sizeof(g_cfg.keys.youtube_client_id), "%s", old_keys.youtube_client_id);
        if (!g_cfg.keys.youtube_client_secret[0])
            snprintf(g_cfg.keys.youtube_client_secret, sizeof(g_cfg.keys.youtube_client_secret), "%s", old_keys.youtube_client_secret);
        if (!g_cfg.keys.youtube_access_token[0])
            snprintf(g_cfg.keys.youtube_access_token, sizeof(g_cfg.keys.youtube_access_token), "%s", old_keys.youtube_access_token);
        if (!g_cfg.keys.youtube_refresh_token[0])
            snprintf(g_cfg.keys.youtube_refresh_token, sizeof(g_cfg.keys.youtube_refresh_token), "%s", old_keys.youtube_refresh_token);
        if (!g_cfg.keys.youtube_channel_name[0])
            snprintf(g_cfg.keys.youtube_channel_name, sizeof(g_cfg.keys.youtube_channel_name), "%s", old_keys.youtube_channel_name);
        if (!g_cfg.keys.youtube_broadcast_id[0])
            snprintf(g_cfg.keys.youtube_broadcast_id, sizeof(g_cfg.keys.youtube_broadcast_id), "%s", old_keys.youtube_broadcast_id);
        if (!g_cfg.keys.facebook_key[0])
            snprintf(g_cfg.keys.facebook_key, sizeof(g_cfg.keys.facebook_key), "%s", old_keys.facebook_key);
        if (!g_cfg.keys.facebook_app_id[0])
            snprintf(g_cfg.keys.facebook_app_id, sizeof(g_cfg.keys.facebook_app_id), "%s", old_keys.facebook_app_id);
        if (!g_cfg.keys.facebook_client_token[0])
            snprintf(g_cfg.keys.facebook_client_token, sizeof(g_cfg.keys.facebook_client_token), "%s", old_keys.facebook_client_token);
        if (!g_cfg.keys.facebook_access_token[0])
            snprintf(g_cfg.keys.facebook_access_token, sizeof(g_cfg.keys.facebook_access_token), "%s", old_keys.facebook_access_token);
        if (!g_cfg.keys.facebook_target_id[0])
            snprintf(g_cfg.keys.facebook_target_id, sizeof(g_cfg.keys.facebook_target_id), "%s", old_keys.facebook_target_id);
        if (!g_cfg.keys.facebook_page_name[0])
            snprintf(g_cfg.keys.facebook_page_name, sizeof(g_cfg.keys.facebook_page_name), "%s", old_keys.facebook_page_name);
        if (!g_cfg.keys.facebook_video_id[0])
            snprintf(g_cfg.keys.facebook_video_id, sizeof(g_cfg.keys.facebook_video_id), "%s", old_keys.facebook_video_id);
        if (!g_cfg.keys.tiktok_key[0])
            snprintf(g_cfg.keys.tiktok_key, sizeof(g_cfg.keys.tiktok_key), "%s", old_keys.tiktok_key);
        if (!g_cfg.keys.kick_key[0])
            snprintf(g_cfg.keys.kick_key, sizeof(g_cfg.keys.kick_key), "%s", old_keys.kick_key);
    }
    vault_zero(&old_keys);
    bng_config_sanitize(&g_cfg);
    int rc = bng_config_save(&g_cfg);
    pthread_mutex_unlock(&g_mtx);
    return rc;
}

int broadcast_start(char *err_out, size_t err_cap) {
    pthread_mutex_lock(&g_mtx);
    int active = (g_state == BNG_STATE_LIVE ||
                  g_state == BNG_STATE_CONNECTING ||
                  g_state == BNG_STATE_RECONNECTING);
    if (active) {
        pthread_mutex_unlock(&g_mtx);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Broadcast already running");
        return -1;
    }

    /* If YouTube is selected & OAuth-linked, ensure a bound liveBroadcast (autoStart+autoStop) exists */
    int want_yt_prep = ((g_cfg.multistream && g_cfg.enable_youtube) ||
                        (!g_cfg.multistream && strcmp(g_cfg.preset, "youtube") == 0)) &&
                       g_cfg.keys.youtube_access_token[0];
    if (want_yt_prep) {
        pthread_mutex_unlock(&g_mtx);
        youtube_api_prepare_broadcast(NULL, NULL);
        pthread_mutex_lock(&g_mtx);
    }

    /* If Facebook, TikTok, or Kick is selected via debug slot, route preset cleanly */
    if (!g_cfg.multistream && strcmp(g_cfg.preset, "custom") == 0 && !g_cfg.enable_custom) {
        if (g_cfg.enable_facebook)    snprintf(g_cfg.preset, sizeof(g_cfg.preset), "facebook");
        else if (g_cfg.enable_tiktok) snprintf(g_cfg.preset, sizeof(g_cfg.preset), "tiktok");
        else if (g_cfg.enable_kick)   snprintf(g_cfg.preset, sizeof(g_cfg.preset), "kick");
    }
    int want_fb_prep = ((g_cfg.multistream && g_cfg.enable_facebook) ||
                        (!g_cfg.multistream && strcmp(g_cfg.preset, "facebook") == 0)) &&
                       g_cfg.keys.facebook_access_token[0];
    if (want_fb_prep) {
        pthread_mutex_unlock(&g_mtx);
        facebook_api_prepare_live(NULL, NULL, NULL);
        pthread_mutex_lock(&g_mtx);
    }

    int ready_targets = 0;
    if (g_cfg.multistream) {
        if (g_cfg.enable_twitch   && g_cfg.twitch_url[0]   && g_cfg.keys.twitch_key[0])   ready_targets++;
        if (g_cfg.enable_youtube  && g_cfg.youtube_url[0]  && g_cfg.keys.youtube_key[0])  ready_targets++;
        if (g_cfg.enable_facebook && g_cfg.facebook_url[0] && g_cfg.keys.facebook_key[0]) ready_targets++;
        if (g_cfg.enable_tiktok   && g_cfg.tiktok_url[0]   && g_cfg.keys.tiktok_key[0])   ready_targets++;
        if (g_cfg.enable_kick     && g_cfg.kick_url[0]     && g_cfg.keys.kick_key[0])     ready_targets++;
        for (uint32_t ci = 0; ci < g_cfg.custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
            if (g_cfg.custom_dests[ci].enabled && g_cfg.custom_dests[ci].url[0] && g_cfg.keys.custom_keys[ci][0])
                ready_targets++;
        }
        if (ready_targets == 0) {
            pthread_mutex_unlock(&g_mtx);
            if (err_out && err_cap) snprintf(err_out, err_cap, "Enable at least one destination with a saved stream key");
            return -1;
        }
    } else {
        const char *aurl = bng_config_active_url(&g_cfg);
        const char *akey = bng_config_active_key(&g_cfg);
        if (!aurl[0] || !akey[0]) {
            pthread_mutex_unlock(&g_mtx);
            if (err_out && err_cap) snprintf(err_out, err_cap, "Set ingest URL and stream key for %s first", g_cfg.preset);
            return -1;
        }
    }

    int join_old = g_worker_running;
    pthread_t old_thr = g_worker_thr;
    g_worker_running = 0;
    pthread_mutex_unlock(&g_mtx);

    if (join_old) pthread_join(old_thr, NULL);

    atomic_store(&g_stop_req, 0);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u);
    int pc = pthread_create(&g_worker_thr, &attr, broadcast_worker, NULL);
    pthread_attr_destroy(&attr);
    if (pc != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed to spawn broadcast thread");
        return -1;
    }
    pthread_mutex_lock(&g_mtx);
    g_worker_running = 1;
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

void broadcast_stop(void) {
    atomic_store(&g_stop_req, 1);
    pthread_mutex_lock(&g_mtx);
    int running = g_worker_running;
    pthread_t thr = g_worker_thr;
    g_worker_running = 0;
    pthread_mutex_unlock(&g_mtx);

    if (running) pthread_join(thr, NULL);
    set_state(BNG_STATE_OFFLINE, NULL);
}
