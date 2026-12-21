/* Console-bound encrypted stream-key vault (/data/broadcast-ng/vault.bin).
 * Uses AES-256-GCM (libSceLibreSsl3) with a key derived from the PS5's
 * OpenPsId + per-file random salt so copied files cannot be decrypted off-console.
 */
#ifndef VAULT_H
#define VAULT_H

#include <stdint.h>

#define BNG_VAULT_DIR        "/data/broadcast-ng"
#define BNG_VAULT_PATH       "/data/broadcast-ng/vault.bin"
#define BNG_MAX_CUSTOM_DESTS 4

typedef struct bng_vault_keys {
    char twitch_key[256];
    char youtube_key[256];
    char custom_key[256]; /* legacy slot 0 alias */
    /* Twitch Helix OAuth credentials (encrypted in vault.bin) */
    char twitch_client_id[64];
    char twitch_access_token[256];
    char twitch_refresh_token[256];
    char twitch_broadcaster_id[32];
    char twitch_login[64];
    /* YouTube Data API v3 OAuth credentials (encrypted in vault.bin) */
    char youtube_client_id[160];
    char youtube_client_secret[128];
    char youtube_access_token[256];
    char youtube_refresh_token[256];
    char youtube_channel_name[128];
    char youtube_broadcast_id[64];
    /* Multi-custom RTMP stream keys (v2 extension, appended for lossless v1 migration) */
    char custom_keys[BNG_MAX_CUSTOM_DESTS][256];
    /* Facebook Live Graph API / RTMPS credentials (v3 extension, appended for lossless v1/v2 migration) */
    char facebook_key[256];
    char facebook_app_id[64];
    char facebook_client_token[128];
    char facebook_access_token[512];
    char facebook_target_id[64];
    char facebook_page_name[128];
    char facebook_video_id[64];
    /* TikTok Live RTMP stream key (v4 extension, appended for lossless v1/v2/v3 migration) */
    char tiktok_key[256];
    /* Kick RTMPS stream key (v5 extension, appended for lossless v1..v4 migration) */
    char kick_key[256];
} bng_vault_keys_t;

/* Load and decrypt stream keys from BNG_VAULT_PATH. Returns 0 on success. */
int  vault_load(bng_vault_keys_t *out);

/* Encrypt and save stream keys to BNG_VAULT_PATH (chmod 0600). Returns 0 on success. */
int  vault_save(const bng_vault_keys_t *keys);

/* Safely zero a bng_vault_keys_t buffer. */
void vault_zero(bng_vault_keys_t *keys);

#endif
