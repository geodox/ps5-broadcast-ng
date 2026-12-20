/* YouTube Data API v3 (Live Streaming) + Google OAuth 2.0 Device Code Grant
 * over libSceLibreSsl3.sprx.
 * Supports:
 *   - Device Code Login (google.com/device)
 *   - Auto-fetch channel name, default RTMP/RTMPS stream key, and active/upcoming broadcast ID
 *   - PUT /youtube/v3/liveBroadcasts (title, description, privacyStatus, with auto refresh_token)
 *   - GET /youtube/v3/videos?part=liveStreamingDetails (concurrentViewers)
 */
#ifndef YOUTUBE_API_H
#define YOUTUBE_API_H

#include <stddef.h>
#include <stdint.h>

/* Optional built-in Google TV/Limited-Input OAuth client (injected at build time
 * via BNG_YT_CLIENT_ID / BNG_YT_CLIENT_SECRET env vars or gitignored .env.local).
 */
#ifndef BNG_DEFAULT_YT_CLIENT_ID
#define BNG_DEFAULT_YT_CLIENT_ID     ""
#endif
#ifndef BNG_DEFAULT_YT_CLIENT_SECRET
#define BNG_DEFAULT_YT_CLIENT_SECRET ""
#endif

typedef struct youtube_auth_state {
    char state[24];            /* "idle", "pending", "linked", "error" */
    char user_code[32];
    char verification_uri[256];
    char channel[128];
    char error[160];
} youtube_auth_state_t;

/* Start Google OAuth 2.0 Device Code Grant flow.
 * If client_id / client_secret are empty, falls back to BNG_DEFAULT_YT_CLIENT_*.
 */
int  youtube_api_start_device_auth(const char *client_id, const char *client_secret,
                                   char *err_out, size_t err_cap);

/* Cancel any in-progress device code poll. */
void youtube_api_cancel_auth(void);

/* Snapshot current auth state for the Web UI. */
void youtube_api_get_auth_state(youtube_auth_state_t *out);

/* Clear YouTube OAuth tokens from vault.bin (unlink YouTube API). */
void youtube_api_unlink(void);

/* Update active/upcoming YouTube liveBroadcast title, description, and/or privacy.
 * Any NULL or empty string preserves the current broadcast value.
 * privacy: "public", "unlisted", or "private" (or NULL/empty to keep current).
 * Returns 0 on success, -1 on failure (or if YouTube OAuth is not linked).
 */
int  youtube_api_set_broadcast_meta(const char *title, const char *description,
                                    const char *privacy, char *err_out, size_t err_cap);

/* Fetch current YouTube concurrent viewer count.
 * Returns >= 0 viewer count, or -1 if unavailable / not linked.
 */
int  youtube_api_fetch_viewers(void);

/* Re-fetch the default YouTube RTMP/RTMPS stream key (and broadcast ID) using
 * stored OAuth tokens, e.g. after a channel's 24h live-streaming unlock completes.
 * Returns 0 on success (key saved to vault.bin), -1 on failure.
 */
int  youtube_api_refresh_stream_key(char *err_out, size_t err_cap);

/* Ensure an active or upcoming YouTube liveBroadcast exists and is bound to our
 * liveStream (with enableAutoStart + enableAutoStop) so RTMPS publish goes live
 * on the channel immediately. Saves broadcast_id to vault.bin.
 */
int  youtube_api_prepare_broadcast(const char *title, const char *privacy);

#endif
