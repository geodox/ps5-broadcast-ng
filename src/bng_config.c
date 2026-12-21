#include "bng_config.h"
#include "stream_log.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

void bng_config_defaults(bng_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->preset, sizeof(cfg->preset), "twitch");
    snprintf(cfg->twitch_url, sizeof(cfg->twitch_url), "rtmp://live.twitch.tv/app");
    snprintf(cfg->youtube_url, sizeof(cfg->youtube_url), "rtmps://a.rtmps.youtube.com/live2");
    snprintf(cfg->facebook_url, sizeof(cfg->facebook_url), "rtmps://live-api-s.facebook.com:443/rtmp");
    cfg->tiktok_url[0] = '\0';
    snprintf(cfg->kick_url, sizeof(cfg->kick_url), "rtmps://fa723fc1b171.global-contribute.live-video.net/app");
    cfg->custom_url[0] = '\0';
    cfg->width = 1920;
    cfg->height = 1080;
    cfg->fps = 60;
    cfg->video_kbps = 6000;
    cfg->audio_kbps = 128;
    cfg->audio_codec = 0; /* AAC-LC default for Twitch/YouTube */
    cfg->full_screen = 0;
    cfg->auto_reconnect = 1;
    cfg->multistream = 0;
    cfg->enable_twitch = 1;
    cfg->enable_youtube = 0;
    cfg->enable_facebook = 0;
    cfg->enable_tiktok = 0;
    cfg->enable_kick = 0;
    cfg->enable_custom = 0;
    cfg->display_comments = 1;
    cfg->include_mic = 0;
    snprintf(cfg->overlay_pos, sizeof(cfg->overlay_pos), "bottomRight");
}

void bng_config_sanitize(bng_config_t *cfg) {
    if (strcmp(cfg->preset, "twitch") != 0 &&
        strcmp(cfg->preset, "youtube") != 0 &&
        strcmp(cfg->preset, "facebook") != 0 &&
        strcmp(cfg->preset, "tiktok") != 0 &&
        strcmp(cfg->preset, "kick") != 0 &&
        strcmp(cfg->preset, "custom") != 0) {
        snprintf(cfg->preset, sizeof(cfg->preset), "custom");
    }
    if (!cfg->twitch_url[0])
        snprintf(cfg->twitch_url, sizeof(cfg->twitch_url), "rtmp://live.twitch.tv/app");
    if (!cfg->youtube_url[0])
        snprintf(cfg->youtube_url, sizeof(cfg->youtube_url), "rtmps://a.rtmps.youtube.com/live2");
    if (!cfg->facebook_url[0])
        snprintf(cfg->facebook_url, sizeof(cfg->facebook_url), "rtmps://live-api-s.facebook.com:443/rtmp");
    if (!cfg->kick_url[0])
        snprintf(cfg->kick_url, sizeof(cfg->kick_url), "rtmps://fa723fc1b171.global-contribute.live-video.net/app");

    if (cfg->height >= 2160)      { cfg->width = 3840; cfg->height = 2160; }
    else if (cfg->height >= 1440) { cfg->width = 2560; cfg->height = 1440; }
    else if (cfg->height >= 1080) { cfg->width = 1920; cfg->height = 1080; }
    else                          { cfg->width = 1280; cfg->height = 720; }

    cfg->fps = (cfg->fps >= 60) ? 60 : 30;
    if (cfg->video_kbps < 1000)  cfg->video_kbps = 1000;
    if (cfg->video_kbps > 25000) cfg->video_kbps = 25000;
    if (cfg->audio_kbps < 64)    cfg->audio_kbps = 64;
    if (cfg->audio_kbps > 320)   cfg->audio_kbps = 320;
    cfg->audio_codec = cfg->audio_codec ? 1u : 0u;
    cfg->full_screen = cfg->full_screen ? 1u : 0u;
    cfg->auto_reconnect = cfg->auto_reconnect ? 1u : 0u;
    cfg->multistream = cfg->multistream ? 1u : 0u;
    cfg->enable_twitch = cfg->enable_twitch ? 1u : 0u;
    cfg->enable_youtube = cfg->enable_youtube ? 1u : 0u;
    cfg->enable_facebook = cfg->enable_facebook ? 1u : 0u;
    cfg->enable_tiktok = cfg->enable_tiktok ? 1u : 0u;
    cfg->enable_kick = cfg->enable_kick ? 1u : 0u;
    if (cfg->custom_count > BNG_MAX_CUSTOM_DESTS) cfg->custom_count = BNG_MAX_CUSTOM_DESTS;
    uint32_t any_cu = 0;
    for (uint32_t i = 0; i < cfg->custom_count; i++) {
        if (!cfg->custom_dests[i].name[0]) {
            if (i == 0) snprintf(cfg->custom_dests[i].name, sizeof(cfg->custom_dests[i].name), "Custom RTMP");
            else        snprintf(cfg->custom_dests[i].name, sizeof(cfg->custom_dests[i].name), "Custom RTMP %u", i + 1);
        }
        cfg->custom_dests[i].enabled = cfg->custom_dests[i].enabled ? 1u : 0u;
        if (cfg->custom_dests[i].enabled) any_cu = 1;
    }
    for (uint32_t i = cfg->custom_count; i < BNG_MAX_CUSTOM_DESTS; i++) {
        cfg->custom_dests[i].enabled = 0;
    }
    cfg->enable_custom = any_cu;
    if (cfg->custom_count > 0) {
        snprintf(cfg->custom_url, sizeof(cfg->custom_url), "%s", cfg->custom_dests[0].url);
        snprintf(cfg->keys.custom_key, sizeof(cfg->keys.custom_key), "%s", cfg->keys.custom_keys[0]);
    } else {
        cfg->custom_url[0] = '\0';
        cfg->keys.custom_key[0] = '\0';
    }
    cfg->display_comments = cfg->display_comments ? 1u : 0u;
    cfg->include_mic = cfg->include_mic ? 1u : 0u;
    if (strcmp(cfg->overlay_pos, "topLeft") != 0 &&
        strcmp(cfg->overlay_pos, "topRight") != 0 &&
        strcmp(cfg->overlay_pos, "bottomLeft") != 0 &&
        strcmp(cfg->overlay_pos, "bottomRight") != 0) {
        snprintf(cfg->overlay_pos, sizeof(cfg->overlay_pos), "bottomRight");
    }
}

void bng_config_recalc_multistream(bng_config_t *cfg) {
    uint32_t cnt = (cfg->enable_twitch ? 1u : 0u) + (cfg->enable_youtube ? 1u : 0u) +
                   (cfg->enable_facebook ? 1u : 0u) + (cfg->enable_tiktok ? 1u : 0u) +
                   (cfg->enable_kick ? 1u : 0u);
    uint32_t any_cu = 0;
    for (uint32_t i = 0; i < cfg->custom_count && i < BNG_MAX_CUSTOM_DESTS; i++) {
        if (cfg->custom_dests[i].enabled) { cnt++; any_cu = 1; }
    }
    cfg->enable_custom = any_cu;
    cfg->multistream = (cnt > 1u) ? 1u : 0u;
    if (cnt == 1u) {
        if (cfg->enable_twitch)        snprintf(cfg->preset, sizeof(cfg->preset), "twitch");
        else if (cfg->enable_youtube)  snprintf(cfg->preset, sizeof(cfg->preset), "youtube");
        else if (cfg->enable_facebook) snprintf(cfg->preset, sizeof(cfg->preset), "facebook");
        else if (cfg->enable_tiktok)   snprintf(cfg->preset, sizeof(cfg->preset), "tiktok");
        else if (cfg->enable_kick)     snprintf(cfg->preset, sizeof(cfg->preset), "kick");
        else                           snprintf(cfg->preset, sizeof(cfg->preset), "custom");
    }
}

const char *bng_config_active_url(const bng_config_t *cfg) {
    if (strcmp(cfg->preset, "twitch") == 0)   return cfg->twitch_url;
    if (strcmp(cfg->preset, "youtube") == 0)  return cfg->youtube_url;
    if (strcmp(cfg->preset, "facebook") == 0) return cfg->facebook_url;
    if (strcmp(cfg->preset, "tiktok") == 0)   return cfg->tiktok_url;
    if (strcmp(cfg->preset, "kick") == 0)     return cfg->kick_url;
    for (uint32_t i = 0; i < cfg->custom_count && i < BNG_MAX_CUSTOM_DESTS; i++) {
        if (cfg->custom_dests[i].enabled && cfg->custom_dests[i].url[0])
            return cfg->custom_dests[i].url;
    }
    if (cfg->custom_count > 0) return cfg->custom_dests[0].url;
    return cfg->custom_url;
}

const char *bng_config_active_key(const bng_config_t *cfg) {
    if (strcmp(cfg->preset, "twitch") == 0)   return cfg->keys.twitch_key;
    if (strcmp(cfg->preset, "youtube") == 0)  return cfg->keys.youtube_key;
    if (strcmp(cfg->preset, "facebook") == 0) return cfg->keys.facebook_key;
    if (strcmp(cfg->preset, "tiktok") == 0)   return cfg->keys.tiktok_key;
    if (strcmp(cfg->preset, "kick") == 0)     return cfg->keys.kick_key;
    for (uint32_t i = 0; i < cfg->custom_count && i < BNG_MAX_CUSTOM_DESTS; i++) {
        if (cfg->custom_dests[i].enabled && cfg->keys.custom_keys[i][0])
            return cfg->keys.custom_keys[i];
    }
    if (cfg->custom_count > 0) return cfg->keys.custom_keys[0];
    return cfg->keys.custom_key;
}

static const char *find_json_key(const char *json, const char *key) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (*p != ':') return NULL;
    p++;
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static int json_get_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = find_json_key(json, key);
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

static int json_get_u32(const char *json, const char *key, uint32_t *out) {
    const char *p = find_json_key(json, key);
    if (!p) return -1;
    if (strncmp(p, "true", 4) == 0)  { *out = 1; return 0; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 0; }
    if (!isdigit((unsigned char)*p)) return -1;
    *out = (uint32_t)strtoul(p, NULL, 10);
    return 0;
}

static void json_write_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') { fputc('\\', fp); fputc(*s, fp); }
        else if (*s == '\n') fputs("\\n", fp);
        else if (*s == '\r') fputs("\\r", fp);
        else if (*s == '\t') fputs("\\t", fp);
        else if ((unsigned char)*s >= 0x20) fputc(*s, fp);
    }
    fputc('"', fp);
}

static void register_key_redactions(const bng_vault_keys_t *k) {
    if (k->twitch_key[0])            log_redact_secret(k->twitch_key);
    if (k->youtube_key[0])           log_redact_secret(k->youtube_key);
    if (k->custom_key[0])            log_redact_secret(k->custom_key);
    for (int i = 0; i < BNG_MAX_CUSTOM_DESTS; i++) {
        if (k->custom_keys[i][0])    log_redact_secret(k->custom_keys[i]);
    }
    if (k->twitch_access_token[0])   log_redact_secret(k->twitch_access_token);
    if (k->twitch_refresh_token[0])  log_redact_secret(k->twitch_refresh_token);
    if (k->youtube_client_secret[0]) log_redact_secret(k->youtube_client_secret);
    if (k->youtube_access_token[0])  log_redact_secret(k->youtube_access_token);
    if (k->youtube_refresh_token[0]) log_redact_secret(k->youtube_refresh_token);
    if (k->facebook_key[0])          log_redact_secret(k->facebook_key);
    if (k->facebook_client_token[0]) log_redact_secret(k->facebook_client_token);
    if (k->facebook_access_token[0]) log_redact_secret(k->facebook_access_token);
    if (k->tiktok_key[0])            log_redact_secret(k->tiktok_key);
    if (k->kick_key[0])              log_redact_secret(k->kick_key);
}

int bng_config_load(bng_config_t *cfg) {
    bng_config_defaults(cfg);

    /* Load encrypted stream keys from console-bound AES-256-GCM vault */
    if (vault_load(&cfg->keys) == 0) {
        slog("[cfg] decrypted stream-key vault (twitch=%d youtube=%d custom=%d)\n",
             cfg->keys.twitch_key[0] ? 1 : 0,
             cfg->keys.youtube_key[0] ? 1 : 0,
             cfg->keys.custom_key[0] ? 1 : 0);
    }

    FILE *fp = fopen(BNG_CONFIG_PATH, "rb");
    if (!fp) {
        register_key_redactions(&cfg->keys);
        return -1;
    }

    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';

    json_get_str(buf, "preset", cfg->preset, sizeof(cfg->preset));
    json_get_str(buf, "twitch_url", cfg->twitch_url, sizeof(cfg->twitch_url));
    json_get_str(buf, "youtube_url", cfg->youtube_url, sizeof(cfg->youtube_url));
    json_get_str(buf, "facebook_url", cfg->facebook_url, sizeof(cfg->facebook_url));
    json_get_str(buf, "tiktok_url", cfg->tiktok_url, sizeof(cfg->tiktok_url));
    json_get_str(buf, "kick_url", cfg->kick_url, sizeof(cfg->kick_url));
    json_get_str(buf, "custom_url", cfg->custom_url, sizeof(cfg->custom_url));
    json_get_u32(buf, "width", &cfg->width);
    json_get_u32(buf, "height", &cfg->height);
    json_get_u32(buf, "fps", &cfg->fps);
    json_get_u32(buf, "video_kbps", &cfg->video_kbps);
    json_get_u32(buf, "audio_kbps", &cfg->audio_kbps);
    json_get_u32(buf, "audio_codec", &cfg->audio_codec);
    json_get_u32(buf, "full_screen", &cfg->full_screen);
    json_get_u32(buf, "auto_reconnect", &cfg->auto_reconnect);
    json_get_u32(buf, "multistream", &cfg->multistream);
    json_get_u32(buf, "enable_twitch", &cfg->enable_twitch);
    json_get_u32(buf, "enable_youtube", &cfg->enable_youtube);
    json_get_u32(buf, "enable_facebook", &cfg->enable_facebook);
    json_get_u32(buf, "enable_tiktok", &cfg->enable_tiktok);
    json_get_u32(buf, "enable_kick", &cfg->enable_kick);
    json_get_u32(buf, "enable_custom", &cfg->enable_custom);
    json_get_u32(buf, "display_comments", &cfg->display_comments);
    json_get_u32(buf, "include_mic", &cfg->include_mic);
    json_get_str(buf, "overlay_pos", cfg->overlay_pos, sizeof(cfg->overlay_pos));

    uint32_t cc = 0;
    if (json_get_u32(buf, "custom_count", &cc) == 0) {
        if (cc > BNG_MAX_CUSTOM_DESTS) cc = BNG_MAX_CUSTOM_DESTS;
        cfg->custom_count = cc;
        for (uint32_t i = 0; i < cc; i++) {
            char kn[32], ku[32], ke[32];
            snprintf(kn, sizeof(kn), "custom%u_name", i);
            snprintf(ku, sizeof(ku), "custom%u_url", i);
            snprintf(ke, sizeof(ke), "custom%u_enabled", i);
            json_get_str(buf, kn, cfg->custom_dests[i].name, sizeof(cfg->custom_dests[i].name));
            json_get_str(buf, ku, cfg->custom_dests[i].url, sizeof(cfg->custom_dests[i].url));
            json_get_u32(buf, ke, &cfg->custom_dests[i].enabled);
        }
    } else if (cfg->custom_url[0] || cfg->keys.custom_key[0] || cfg->keys.custom_keys[0][0]) {
        /* Migrate legacy single custom_url/enable_custom into custom_dests[0] */
        cfg->custom_count = 1;
        snprintf(cfg->custom_dests[0].name, sizeof(cfg->custom_dests[0].name), "Custom RTMP");
        snprintf(cfg->custom_dests[0].url, sizeof(cfg->custom_dests[0].url), "%s", cfg->custom_url);
        cfg->custom_dests[0].enabled = cfg->enable_custom ? 1u : 0u;
    }

    /* Migrate any legacy plaintext stream_key from old config.json into vault.bin */
    char legacy_key[256] = {0};
    int migrated = 0;
    if (json_get_str(buf, "stream_key", legacy_key, sizeof(legacy_key)) == 0 && legacy_key[0]) {
        if (strcmp(cfg->preset, "twitch") == 0 && !cfg->keys.twitch_key[0])
            snprintf(cfg->keys.twitch_key, sizeof(cfg->keys.twitch_key), "%s", legacy_key);
        else if (strcmp(cfg->preset, "youtube") == 0 && !cfg->keys.youtube_key[0])
            snprintf(cfg->keys.youtube_key, sizeof(cfg->keys.youtube_key), "%s", legacy_key);
        else if (!cfg->keys.custom_key[0])
            snprintf(cfg->keys.custom_key, sizeof(cfg->keys.custom_key), "%s", legacy_key);
        memset(legacy_key, 0, sizeof(legacy_key));
        migrated = 1;
    }

    bng_config_sanitize(cfg);
    register_key_redactions(&cfg->keys);
    if (migrated) {
        slog("[cfg] migrated legacy plaintext stream_key into encrypted vault.bin\n");
        bng_config_save(cfg);
    }
    return 0;
}

int bng_config_save(const bng_config_t *cfg) {
    mkdir(BNG_DATA_DIR, 0700);
    chmod(BNG_DATA_DIR, 0700);

    /* Save stream keys exclusively to encrypted vault.bin (chmod 0600) */
    if (vault_save(&cfg->keys) != 0) {
        slog("[cfg] WARN: failed saving encrypted vault.bin\n");
    }

    /* Save non-secret settings to config.json (zero secrets on disk in plaintext) */
    FILE *fp = fopen(BNG_CONFIG_PATH, "wb");
    if (!fp) {
        slog("[cfg] failed to open %s for write\n", BNG_CONFIG_PATH);
        return -1;
    }
    fprintf(fp, "{\n");
    fprintf(fp, "  \"preset\": ");      json_write_escaped(fp, cfg->preset);      fprintf(fp, ",\n");
    fprintf(fp, "  \"twitch_url\": ");   json_write_escaped(fp, cfg->twitch_url);   fprintf(fp, ",\n");
    fprintf(fp, "  \"youtube_url\": ");  json_write_escaped(fp, cfg->youtube_url);  fprintf(fp, ",\n");
    fprintf(fp, "  \"facebook_url\": "); json_write_escaped(fp, cfg->facebook_url); fprintf(fp, ",\n");
    fprintf(fp, "  \"tiktok_url\": ");   json_write_escaped(fp, cfg->tiktok_url);   fprintf(fp, ",\n");
    fprintf(fp, "  \"kick_url\": ");     json_write_escaped(fp, cfg->kick_url);     fprintf(fp, ",\n");
    fprintf(fp, "  \"custom_url\": ");   json_write_escaped(fp, cfg->custom_url);   fprintf(fp, ",\n");
    fprintf(fp, "  \"width\": %u,\n",          cfg->width);
    fprintf(fp, "  \"height\": %u,\n",         cfg->height);
    fprintf(fp, "  \"fps\": %u,\n",            cfg->fps);
    fprintf(fp, "  \"video_kbps\": %u,\n",     cfg->video_kbps);
    fprintf(fp, "  \"audio_kbps\": %u,\n",     cfg->audio_kbps);
    fprintf(fp, "  \"audio_codec\": %u,\n",    cfg->audio_codec);
    fprintf(fp, "  \"full_screen\": %u,\n",     cfg->full_screen);
    fprintf(fp, "  \"auto_reconnect\": %u,\n",  cfg->auto_reconnect);
    fprintf(fp, "  \"multistream\": %u,\n",     cfg->multistream);
    fprintf(fp, "  \"enable_twitch\": %u,\n",   cfg->enable_twitch);
    fprintf(fp, "  \"enable_youtube\": %u,\n",  cfg->enable_youtube);
    fprintf(fp, "  \"enable_facebook\": %u,\n", cfg->enable_facebook);
    fprintf(fp, "  \"enable_tiktok\": %u,\n",   cfg->enable_tiktok);
    fprintf(fp, "  \"enable_kick\": %u,\n",     cfg->enable_kick);
    fprintf(fp, "  \"enable_custom\": %u,\n",   cfg->enable_custom);
    fprintf(fp, "  \"custom_count\": %u,\n",    cfg->custom_count);
    for (uint32_t i = 0; i < cfg->custom_count && i < BNG_MAX_CUSTOM_DESTS; i++) {
        fprintf(fp, "  \"custom%u_name\": ", i); json_write_escaped(fp, cfg->custom_dests[i].name); fprintf(fp, ",\n");
        fprintf(fp, "  \"custom%u_url\": ", i);  json_write_escaped(fp, cfg->custom_dests[i].url);  fprintf(fp, ",\n");
        fprintf(fp, "  \"custom%u_enabled\": %u,\n", i, cfg->custom_dests[i].enabled);
    }
    fprintf(fp, "  \"display_comments\": %u,\n", cfg->display_comments);
    fprintf(fp, "  \"include_mic\": %u,\n",      cfg->include_mic);
    fprintf(fp, "  \"overlay_pos\": "); json_write_escaped(fp, cfg->overlay_pos); fprintf(fp, "\n");
    fprintf(fp, "}\n");
    fclose(fp);
    register_key_redactions(&cfg->keys);
    return 0;
}
