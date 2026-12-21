/* Facebook Live Graph API + Device Login Grant over libSceLibreSsl3.sprx.
 * Supports:
 *   - Device Login (facebook.com/device)
 *   - Auto-resolve Facebook Page (or user profile) + Page Access Token
 *   - Auto-create LIVE_NOW live_video -> secure_stream_url (RTMPS) + live_video ID
 *   - Update title/description, fetch live_views, end live video cleanly
 */
#ifndef FACEBOOK_API_H
#define FACEBOOK_API_H

#include <stddef.h>
#include <stdint.h>

/* Optional built-in Meta App credentials (injected at build time via
 * BNG_FB_APP_ID / BNG_FB_CLIENT_TOKEN env vars or gitignored .env.local).
 */
#ifndef BNG_DEFAULT_FB_APP_ID
#define BNG_DEFAULT_FB_APP_ID       ""
#endif
#ifndef BNG_DEFAULT_FB_CLIENT_TOKEN
#define BNG_DEFAULT_FB_CLIENT_TOKEN ""
#endif

typedef struct facebook_auth_state {
    char state[24];            /* "idle", "pending", "linked", "error" */
    char user_code[32];
    char verification_uri[256];
    char page_name[128];
    char error[160];
} facebook_auth_state_t;

int  facebook_api_start_device_auth(const char *app_id, const char *client_token,
                                    char *err_out, size_t err_cap);
void facebook_api_cancel_auth(void);
void facebook_api_get_auth_state(facebook_auth_state_t *out);
void facebook_api_unlink(void);

int  facebook_api_prepare_live(const char *title, const char *description, const char *privacy);
int  facebook_api_set_meta(const char *title, const char *description, const char *privacy,
                           char *err_out, size_t err_cap);
void facebook_api_end_live(void);
int  facebook_api_fetch_viewers(void);

#endif
