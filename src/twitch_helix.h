/* Twitch Helix API + OAuth 2.0 Device Code Grant over libSceLibreSsl3.sprx.
 * Supports:
 *   - Device Code Login (no client_secret / redirect URI needed)
 *   - Auto-fetch broadcaster_id, login, and stream key
 *   - PATCH /helix/channels (set stream title, with automatic refresh_token retry)
 *   - GET /helix/streams (live viewer count)
 */
#ifndef TWITCH_HELIX_H
#define TWITCH_HELIX_H

#include <stddef.h>
#include <stdint.h>

/* Built-in Public Twitch OAuth Client-ID (no client_secret; safe for distributed apps). */
#define BNG_DEFAULT_TWITCH_CLIENT_ID "yxiavui08mb7b5w0rwa65zz8pai1ff"

typedef struct twitch_auth_state {
    char state[24];            /* "idle", "pending", "linked", "error" */
    char user_code[32];
    char verification_uri[256];
    char login[64];
    char error[160];
} twitch_auth_state_t;

/* Start Twitch Device Code Grant flow using `client_id`.
 * Spawns a background poller that saves tokens + broadcaster_id + stream_key into vault.bin.
 */
int  twitch_helix_start_device_auth(const char *client_id, char *err_out, size_t err_cap);

/* Cancel any in-progress device code poll. */
void twitch_helix_cancel_auth(void);

/* Snapshot current auth state for the Web UI. */
void twitch_helix_get_auth_state(twitch_auth_state_t *out);

/* Clear Twitch OAuth tokens from vault.bin (unlink Twitch Helix). */
void twitch_helix_unlink(void);

/* Update Twitch channel title and/or game category (by name) via PATCH /helix/channels.
 * Either title or game_name may be NULL/empty. Auto-refreshes token on 401.
 * Returns 0 on success, -1 on failure (or if Twitch OAuth is not linked).
 */
int  twitch_helix_set_channel_info(const char *title, const char *game_name,
                                   char *err_out, size_t err_cap);
int  twitch_helix_set_title(const char *title, char *err_out, size_t err_cap);

/* Fetch current Twitch live viewer count via GET /helix/streams.
 * Returns >= 0 viewer count, or -1 if unavailable / not linked.
 */
int  twitch_helix_fetch_viewers(void);

#endif
