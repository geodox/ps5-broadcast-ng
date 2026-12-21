#ifndef BNG_CONFIG_H
#define BNG_CONFIG_H

#include "vault.h"
#include <stdint.h>

#define BNG_DATA_DIR    "/data/broadcast-ng"
#define BNG_CONFIG_PATH "/data/broadcast-ng/config.json"

typedef struct bng_custom_dest {
    char     name[48];
    char     url[512];
    uint32_t enabled;
} bng_custom_dest_t;

typedef struct bng_config {
    char              preset[32];       /* "twitch", "youtube", "facebook", "tiktok", "kick", "custom" */
    char              twitch_url[256];
    char              youtube_url[256];
    char              facebook_url[256];
    char              tiktok_url[512];
    char              kick_url[512];
    char              custom_url[512];  /* mirrors custom_dests[0].url */
    bng_custom_dest_t custom_dests[BNG_MAX_CUSTOM_DESTS];
    uint32_t          custom_count;     /* 0..BNG_MAX_CUSTOM_DESTS */
    bng_vault_keys_t  keys;             /* stored ONLY in AES-256-GCM vault.bin */
    uint32_t          width;            /* 1280, 1920, 2560, 3840 */
    uint32_t          height;           /* 720, 1080, 1440, 2160 */
    uint32_t          fps;              /* 30 or 60 */
    uint32_t          video_kbps;       /* 1000..25000 */
    uint32_t          audio_kbps;       /* 64..320 */
    uint32_t          audio_codec;      /* 0 = AAC-LC, 1 = Opus (Enhanced RTMP) */
    uint32_t          full_screen;      /* 0 = game only, 1 = whole screen */
    uint32_t          auto_reconnect;   /* 0 or 1 */
    uint32_t          multistream;      /* 0 = active preset only, 1 = all enabled targets */
    uint32_t          enable_twitch;    /* 0 or 1 */
    uint32_t          enable_youtube;   /* 0 or 1 */
    uint32_t          enable_facebook;  /* 0 or 1 */
    uint32_t          enable_tiktok;    /* 0 or 1 */
    uint32_t          enable_kick;      /* 0 or 1 */
    uint32_t          enable_custom;    /* 0 or 1 (mirrors any enabled custom dest) */
    uint32_t          display_comments; /* 0 or 1: show live chat overlay on PS5 */
    uint32_t          include_mic;      /* 0 or 1: capture & mix DualSense/USB mic audio */
    char              overlay_pos[16];  /* "topLeft", "topRight", "bottomLeft", "bottomRight" */
} bng_config_t;

void        bng_config_defaults(bng_config_t *cfg);
void        bng_config_sanitize(bng_config_t *cfg);
void        bng_config_recalc_multistream(bng_config_t *cfg);
int         bng_config_load(bng_config_t *cfg);
int         bng_config_save(const bng_config_t *cfg);

const char *bng_config_active_url(const bng_config_t *cfg);
const char *bng_config_active_key(const bng_config_t *cfg);

#endif
